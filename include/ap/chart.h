#pragma once

// 打歌核心算法：谱面时间轴 -> 触摸手势 -> 逐帧调度。
//
// 这一层不依赖 Android / 游戏内存，可以单独在 PC 上编译和测试
// （见 tests/chart_test.cpp）。
//
// 与旧实现相比的关键变化：
//   * 每帧只处理"正在按/即将按"的手势，不再遍历整张谱面；
//   * 坐标一直在世界坐标系里算，由调用方逐帧投影，判定线移动/旋转、
//     镜头移动都不会产生陈旧坐标；
//   * 判定线位置时间轴对"事件之间的空隙"做保持处理，不会丢 note，
//     零时长事件也不会除零；
//   * Hold 全程跟踪判定线直到结束时多按一会儿，Drag 用一段带加速度的
//     滑动触发，连打的 Flick 用同一根手指滑过去；
//   * 手指不够时按优先级抢占（Drag 先让位，Hold 最后），避免漏掉长条。

#include "ap/math.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace ap::chart {

inline constexpr float kEpsilon = 1e-6f;

// 判定线移动事件：在 [time, time + duration] 内从 from 线性移动到 to。
struct line_event {
    float time = 0.f;
    float duration = 0.f;
    vec2 from{};
    vec2 to{};
};

// 判定线的位置时间轴。
class line {
  public:
    void set_events(std::vector<line_event> events) {
        events_ = std::move(events);
        std::stable_sort(events_.begin(), events_.end(),
                         [](const line_event &a, const line_event &b) {
                             return a.time < b.time;
                         });
    }

    const std::vector<line_event> &events() const noexcept { return events_; }

    // 任意时刻判定线中心的世界坐标。
    //   * 首个事件之前保持首事件起点；
    //   * 事件之间有空隙时保持上一个事件的终点（旧实现会把这段的 note 丢掉）；
    //   * 零时长事件直接取终点，不会除零。
    vec2 position_at(float t) const noexcept {
        if (events_.empty())
            return {};

        const auto it = std::upper_bound(
            events_.begin(), events_.end(), t,
            [](float v, const line_event &e) { return v < e.time; });

        if (it == events_.begin())
            return events_.front().from;

        const line_event &e = *(it - 1);
        if (e.duration <= kEpsilon)
            return e.to;

        const float k = (t - e.time) / e.duration;
        if (k >= 1.f)
            return e.to;
        if (k <= 0.f)
            return e.from;

        return {lerp(e.from.x, e.to.x, k), lerp(e.from.y, e.to.y, k)};
    }

  private:
    std::vector<line_event> events_;
};

// 谱面 note（从游戏内存读出后填入）。
struct note {
    enum class kind : int { click = 1, flick = 2, hold = 3, drag = 4 };

    kind type = kind::click;
    int line_index = 0;
    float position_x = 0.f;
    float time = 0.f;     // 判定时间
    float duration = 0.f; // Hold 的持续时间，其它类型为 0
};

// 可调参数。时间单位为秒，距离单位为世界单位。
struct config {
    // 点击类提前按下的时间：补偿"读取 nowTime -> 注入触摸 -> 游戏处理"
    // 这段固有延迟。判定偏晚就加大，偏早就减小（可以是负数）。
    float hit_lead = 0.010f;

    // Tap / Flick 最短按住时间：至少要覆盖游戏的一个输入帧，
    // 否则按下和抬起可能落在同一帧里被合并掉。
    float tap_hold = 0.018f;

    // Hold 结束时多按住的保险时间，保证尾判不会提前松手。
    float hold_extra = 0.020f;

    // Drag 提前按下的时间（黄键判定很宽松，早按更安全）。
    float drag_lead = 0.040f;

    // Drag 滑动动作的总时长与速度（世界单位/秒）。
    float drag_duration = 0.075f;
    float drag_speed_begin = 20.f;
    float drag_speed_end = 30.f;

    // 连打 Flick 串成一条滑键的限制。
    float chain_max_gap = 0.30f;
    float chain_max_distance = 2.f;
};

inline config sanitize(config c) noexcept {
    c.hit_lead = clamp(c.hit_lead, -0.3f, 0.3f);
    c.tap_hold = clamp(c.tap_hold, 0.004f, 1.f);
    c.hold_extra = clamp(c.hold_extra, 0.f, 0.5f);
    c.drag_lead = clamp(c.drag_lead, -0.3f, 0.3f);
    c.drag_duration = clamp(c.drag_duration, 0.001f, 1.f);
    c.drag_speed_begin = clamp(c.drag_speed_begin, 0.f, 500.f);
    c.drag_speed_end = clamp(c.drag_speed_end, 0.f, 500.f);
    c.chain_max_gap = clamp(c.chain_max_gap, 0.f, 5.f);
    c.chain_max_distance = clamp(c.chain_max_distance, 0.f, 100.f);
    return c;
}

// 一根手指从按下到抬起之间要完成的一次动作。
struct gesture {
    enum class kind { tap, hold, drag, slide };

    struct waypoint {
        float time = 0.f;
        int line_index = 0;
        float position_x = 0.f;
    };

    static constexpr std::size_t max_waypoints = 8;

    kind type = kind::tap;

    float press_time = 0.f;   // 按下时刻（已包含提前量）
    float release_time = 0.f; // 抬起时刻

    float start_time = 0.f; // note 判定时间
    float end_time = 0.f;   // Hold 结束 / Drag 滑动结束 / Slide 末点

    int line_index = 0; // tap / hold / drag 使用
    float position_x = 0.f;

    // Drag 的滑动参数：displacement = v0 * dt + 0.5 * a * dt^2
    float drag_speed_begin = 0.f;
    float drag_accel = 0.f;

    std::uint8_t waypoint_count = 0;
    std::array<waypoint, max_waypoints> waypoints{};

    // 运行期状态
    int finger = -1;
    bool dead = false;

    bool is_slide() const noexcept { return type == kind::slide; }

    template <typename ThetaSource>
    static vec2 waypoint_world(const waypoint &w,
                               const std::vector<line> &lines,
                               ThetaSource &&theta_of) {
        const vec2 center =
            lines[static_cast<std::size_t>(w.line_index)].position_at(w.time);
        return center + rotate({w.position_x, 0.f},
                               theta_of(w.line_index) * deg_to_rad);
    }

    // 谱面时间 t 时这根手指应该在的世界坐标。
    // theta_of(line) 返回判定线当前旋转角（度），由调用方按帧缓存。
    template <typename ThetaSource>
    vec2 world_at(float t, const std::vector<line> &lines,
                  ThetaSource &&theta_of) const {
        const float tt = clamp(t, start_time, end_time);

        // 连打 Flick：在相邻两个 note 的世界坐标之间线性滑动。
        if (is_slide() && waypoint_count > 1) {
            std::size_t i = 1;
            while (i + 1 < waypoint_count && waypoints[i].time <= tt)
                ++i;

            const waypoint &a = waypoints[i - 1];
            const waypoint &b = waypoints[i];

            const vec2 wa = waypoint_world(a, lines, theta_of);
            const vec2 wb = waypoint_world(b, lines, theta_of);

            const float span = b.time - a.time;
            const float k =
                span > kEpsilon ? clamp((tt - a.time) / span, 0.f, 1.f) : 1.f;
            return {lerp(wa.x, wb.x, k), lerp(wa.y, wb.y, k)};
        }

        const vec2 center =
            lines[static_cast<std::size_t>(line_index)].position_at(tt);

        // Drag 沿着判定线的法线方向（也就是 note 的掉落方向）甩出去。
        float local_y = 0.f;
        if (type == kind::drag) {
            const float dt = clamp(tt - start_time, 0.f, end_time - start_time);
            local_y = drag_speed_begin * dt + 0.5f * drag_accel * dt * dt;
        }

        return center + rotate({position_x, local_y},
                               theta_of(line_index) * deg_to_rad);
    }
};

class scheduler {
  public:
    struct statistics {
        std::size_t notes = 0;
        std::size_t gestures = 0;
        std::size_t dropped = 0; // 卡顿导致整个窗口都错过而放弃的手势
        std::size_t stolen = 0;  // 因为手指不够被抢占的手势
    };

    // 一次性把整张谱面编译成手势序列。
    void build(std::vector<note> notes, std::vector<line> lines,
               const config &cfg) {
        cfg_ = sanitize(cfg);
        lines_ = std::move(lines);
        notes_ = std::move(notes);

        std::erase_if(notes_, [this](const note &n) {
            return !std::isfinite(n.time) || !std::isfinite(n.position_x) ||
                   !std::isfinite(n.duration) || n.line_index < 0 ||
                   n.line_index >= static_cast<int>(lines_.size());
        });

        std::stable_sort(notes_.begin(), notes_.end(),
                         [](const note &a, const note &b) {
                             return a.time < b.time;
                         });

        rebuild();
    }

    // 只改参数、重新生成手势，保留谱面数据。会先释放正在按着的手指。
    template <typename Sink> void configure(const config &cfg, Sink &&sink) {
        cfg_ = sanitize(cfg);
        if (!notes_.empty() || !gestures_.empty()) {
            reset(sink);
            rebuild();
        }
    }

    // 每帧推进。sink 负责真正的手指操作：
    //   int  press(vec2 world)          分配手指并按下，返回手指 id，-1 表示失败
    //   void move(int finger, vec2)     移动
    //   void release(int finger)        抬起
    // theta_of(line) 返回判定线当前旋转角（度）。
    // 返回 false 表示这一局已经打完。
    template <typename Sink, typename ThetaSource>
    bool update(float now, Sink &&sink, ThetaSource &&theta_of) {
        // 1. 到点的手势进入活动列表
        while (cursor_ < gestures_.size() &&
               gestures_[cursor_].press_time <= now) {
            gesture &g = gestures_[cursor_++];
            if (now >= g.release_time) {
                ++dropped_; // 掉帧太严重，窗口已经过去
                continue;
            }
            active_.push_back(&g);
        }

        // 2. 驱动活动手势
        for (std::size_t i = 0; i < active_.size();) {
            gesture &g = *active_[i];

            if (g.dead) {
                remove_at(i);
                continue;
            }

            if (g.finger < 0) {
                const vec2 target = g.world_at(now, lines_, theta_of);
                int finger = sink.press(target);

                if (finger < 0) {
                    // 手指用完了：抢一个优先级最低的，然后在腾出来的手指上重新按下
                    if (steal(sink) >= 0)
                        finger = sink.press(target);
                }

                if (finger < 0) {
                    ++dropped_;
                    remove_at(i);
                    continue;
                }

                g.finger = finger;
            } else {
                sink.move(g.finger, g.world_at(now, lines_, theta_of));
            }

            if (now >= g.release_time) {
                sink.release(g.finger);
                g.finger = -1;
                remove_at(i);
                continue;
            }

            ++i;
        }

        return !finished();
    }

    // 释放所有手指并回到谱面开头（重开一局时用）。
    template <typename Sink> void reset(Sink &&sink) {
        for (gesture *g : active_)
            if (g->finger >= 0) {
                sink.release(g->finger);
                g->finger = -1;
            }
        active_.clear();

        for (auto &g : gestures_) {
            g.finger = -1;
            g.dead = false;
        }

        cursor_ = 0;
        dropped_ = 0;
        stolen_ = 0;
    }

    void clear() noexcept {
        active_.clear();
        gestures_.clear();
        notes_.clear();
        lines_.clear();
        cursor_ = 0;
        dropped_ = 0;
        stolen_ = 0;
    }

    bool empty() const noexcept { return gestures_.empty(); }

    bool finished() const noexcept {
        return cursor_ >= gestures_.size() && active_.empty();
    }

    statistics stats() const noexcept {
        return {notes_.size(), gestures_.size(), dropped_, stolen_};
    }

    const std::vector<gesture> &gestures() const noexcept { return gestures_; }
    const std::vector<line> &lines() const noexcept { return lines_; }
    const config &settings() const noexcept { return cfg_; }
    std::size_t active_count() const noexcept { return active_.size(); }

  private:
    void remove_at(std::size_t i) noexcept {
        active_[i] = active_.back();
        active_.pop_back();
    }

    // 抢占优先级最低的手势，返回空出来的手指。
    template <typename Sink> int steal(Sink &sink) {
        gesture *victim = nullptr;

        for (gesture *g : active_) {
            if (g->finger < 0 || g->dead)
                continue;
            if (victim == nullptr || priority(*g) < priority(*victim) ||
                (priority(*g) == priority(*victim) &&
                 g->release_time < victim->release_time))
                victim = g;
        }

        if (victim == nullptr)
            return -1;

        const int finger = victim->finger;
        sink.release(finger);
        victim->finger = -1;
        victim->dead = true;
        ++stolen_;
        return finger;
    }

    static int priority(const gesture &g) noexcept {
        switch (g.type) {
        case gesture::kind::hold:
            return 4; // 长条最值钱，最后才让位
        case gesture::kind::slide:
            return 3;
        case gesture::kind::tap:
            return 2;
        case gesture::kind::drag:
            return 1; // 黄键最宽松，先让位
        }
        return 0;
    }

    vec2 unrotated_position(const note &n) const {
        return lines_[static_cast<std::size_t>(n.line_index)].position_at(
                   n.time) +
               vec2{n.position_x, 0.f};
    }

    gesture make_tap(const note &n) const {
        gesture g;
        g.type = gesture::kind::tap;
        g.line_index = n.line_index;
        g.position_x = n.position_x;
        g.start_time = n.time;
        g.end_time = n.time;
        g.press_time = n.time - cfg_.hit_lead;
        g.release_time = g.press_time + cfg_.tap_hold;
        g.waypoints[0] = {n.time, n.line_index, n.position_x};
        g.waypoint_count = 1;
        return g;
    }

    // Flick 默认是单点；如果后面紧跟同一位置附近的 Flick，就串成一条滑键，
    // 用一根手指滑过去（跟真人打滑键的手势一致）。
    gesture make_flick(std::size_t head, std::vector<bool> &consumed) const {
        const note &first = notes_[head];

        gesture g;
        g.type = gesture::kind::tap;
        g.line_index = first.line_index;
        g.position_x = first.position_x;
        g.waypoints[0] = {first.time, first.line_index, first.position_x};
        g.waypoint_count = 1;

        float last_time = first.time;
        vec2 last_pos = unrotated_position(first);

        for (std::size_t j = head + 1;
             j < notes_.size() && g.waypoint_count < gesture::max_waypoints;
             ++j) {
            if (consumed[j])
                break;

            const note &next = notes_[j];
            if (next.type != note::kind::flick)
                break;
            if (next.time - last_time > cfg_.chain_max_gap)
                break;

            const vec2 pos = unrotated_position(next);
            if (distance(pos, last_pos) > cfg_.chain_max_distance)
                break;

            consumed[j] = true;
            g.waypoints[g.waypoint_count++] = {next.time, next.line_index,
                                               next.position_x};
            last_time = next.time;
            last_pos = pos;
        }

        g.start_time = g.waypoints[0].time;
        g.end_time = g.waypoints[g.waypoint_count - 1].time;
        g.press_time = g.start_time - cfg_.hit_lead;

        if (g.waypoint_count > 1) {
            g.type = gesture::kind::slide;
            g.release_time = g.end_time + cfg_.tap_hold;
        } else {
            g.release_time = g.press_time + cfg_.tap_hold;
        }

        g.release_time = std::max(g.release_time, g.press_time + cfg_.tap_hold);
        return g;
    }

    gesture make_hold(const note &n) const {
        gesture g;
        g.type = gesture::kind::hold;
        g.line_index = n.line_index;
        g.position_x = n.position_x;
        g.start_time = n.time;
        g.end_time = n.time + std::max(n.duration, 0.f);
        g.press_time = g.start_time - cfg_.hit_lead;
        g.release_time = g.end_time + cfg_.hold_extra;
        g.release_time = std::max(g.release_time, g.press_time + cfg_.tap_hold);
        g.waypoints[0] = {n.time, n.line_index, n.position_x};
        g.waypoint_count = 1;
        return g;
    }

    gesture make_drag(const note &n) const {
        gesture g;
        g.type = gesture::kind::drag;
        g.line_index = n.line_index;
        g.position_x = n.position_x;
        g.start_time = n.time;
        g.end_time = n.time + cfg_.drag_duration;
        g.press_time = g.start_time - cfg_.drag_lead;
        g.release_time = std::max(g.end_time, g.press_time + cfg_.tap_hold);
        g.drag_speed_begin = cfg_.drag_speed_begin;
        g.drag_accel =
            (cfg_.drag_speed_end - cfg_.drag_speed_begin) / cfg_.drag_duration;
        g.waypoints[0] = {n.time, n.line_index, n.position_x};
        g.waypoint_count = 1;
        return g;
    }

    void rebuild() {
        active_.clear();
        gestures_.clear();
        cursor_ = 0;
        dropped_ = 0;
        stolen_ = 0;

        std::vector<bool> consumed(notes_.size(), false);
        gestures_.reserve(notes_.size());

        for (std::size_t i = 0; i < notes_.size(); ++i) {
            if (consumed[i])
                continue;
            consumed[i] = true;

            const note &n = notes_[i];
            switch (n.type) {
            case note::kind::click:
                gestures_.push_back(make_tap(n));
                break;
            case note::kind::flick:
                gestures_.push_back(make_flick(i, consumed));
                break;
            case note::kind::hold:
                gestures_.push_back(make_hold(n));
                break;
            case note::kind::drag:
                gestures_.push_back(make_drag(n));
                break;
            }
        }

        // 按按下时间排序，保证唤醒顺序；同一时刻保持谱面顺序。
        std::stable_sort(gestures_.begin(), gestures_.end(),
                         [](const gesture &a, const gesture &b) {
                             return a.press_time < b.press_time;
                         });
    }

    std::vector<note> notes_;
    std::vector<line> lines_;
    std::vector<gesture> gestures_;
    std::vector<gesture *> active_;
    std::size_t cursor_ = 0;
    std::size_t dropped_ = 0;
    std::size_t stolen_ = 0;
    config cfg_{};
};

} // namespace ap::chart
