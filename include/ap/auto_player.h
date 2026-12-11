#pragma once

#include "ap/chart.h"
#include "ap/il2cpp/il2cpp.h"
#include "ap/mem/map.h"
#include "ap/mem/mem.h"
#include "ap/meta/log.h"
#include "il2cpp/class.h"
#include "mem/offset.h"
#include "touch/touch_controller.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <climits>
#include <cmath>
#include <cstdint>
#include <sys/types.h>
#include <utility>
#include <vector>

namespace ap {

namespace detail {

struct judge_line_event {
    std::array<char, 0x10> _;

    float startTime; // 0x10
    float endTime;   // 0x14
    float start;     // 0x18
    float end;       // 0x1C
    float start2;    // 0x20
    float end2;      // 0x24
};

struct chart_note {
    mem::offval<chart::note::kind, 0x10> type;
    mem::offval<float, 0x18> positionX;
    mem::offval<float, 0x1C> holdTime;
    mem::offval<float, 0x2C> realTime;

    mem::offval<int, 0x30> judgeLineIndex; // 0x30

    mem::offsettable _;
};

struct judge_line_control {
    mem::offval<int, 0x80> index;
    mem::offval<float, 0x84> theta;

    mem::ptrval<il2cpp::list<chart_note>, 0xA0> notesAbove;
    mem::ptrval<il2cpp::list<chart_note>, 0xA8> notesBelow;
    mem::ptrval<il2cpp::list<judge_line_event>, 0xB8> judgeLineMoveEvents;

    mem::offsettable _;
};

struct judge_control {
    mem::ptrval<il2cpp::list<judge_line_control>, 0x28>
        judgeLineControls;            // 0x28
    mem::offval<float, 0x40> nowTime; // 0x40

    mem::offsettable _;
};

struct level_control {
    mem::ptrval<judge_control, 0x38> judgeControl; // 0x38

    mem::ptrval<il2cpp::camera, 0xC8> backgroundCamera; // 0xC8
    mem::offval<float, 0x138> screenW;                  // 0x138
    mem::offval<float, 0x13C> screenH;                  // 0x13C

    mem::offsettable _;
};

} // namespace detail

inline static std::atomic_bool is_init_il2cpp = false;

// 自动打歌。
//
// 与旧实现的区别：
//   * 谱面只在 create() 时读一次，编译成"手势序列"；run() 每帧只处理
//     正在按和即将按的手势，不再遍历整张谱面；
//   * 每帧重新读判定线角度和背景相机矩阵，坐标实时投影，镜头/判定线
//     移动时不会用到过期坐标；
//   * nowTime 每帧只读一次，theta 只读正在用的判定线（按帧缓存）；
//   * 手指不够时按优先级抢占，不会因为一串 Drag 把 Hold 挤掉。
class auto_player {
  public:
    static constexpr std::size_t max_fingers = 10;

    explicit auto_player(pid_t pid, int real_finger_max) noexcept
        : accessor(pid), touch_controller(real_finger_max) {}

    void init() {
        il2cpp_base = mem::map64(accessor.get_pid())
                          .parse_only("libil2cpp.so")
                          .get_module(accessor)
                          ->start;

        bool older = is_init_il2cpp.load(std::memory_order_relaxed);
        if (is_init_il2cpp.compare_exchange_strong(older, true))
            il2cpp::init_ctx(accessor.get_pid(), il2cpp_base);

        level_control_class = il2cpp::assembly::create("Assembly-CSharp.dll")
                                  .get_class("", "LevelControl");
    }

    bool create() {
        auto lv_obj_addrs = level_control_class.find_object();

        if (lv_obj_addrs.empty())
            return false;

        accessor.read(lv_obj_addrs.at(0), level_control);

        screen_w_ = std::max(
            1, static_cast<int>(std::lround(level_control.screenW.value())));
        screen_h_ = std::max(
            1, static_cast<int>(std::lround(level_control.screenH.value())));

        il2cpp::camera::width = screen_w_;
        il2cpp::camera::height = screen_h_;

        // 游戏是横屏，触摸设备上报的是竖屏坐标，所以这里故意把宽高转置。
        touch_controller.set_screen_wh(screen_h_, screen_w_);

        LOGI("camera=%lx, width=%d, height=%d",
             level_control.backgroundCamera.address(), screen_w_, screen_h_);

        build();
        return true;
    }

    bool run() {
        begin_frame();
        refresh_camera();

        const float now = level_control.judgeControl->nowTime.value();

        // 重开一局 / 换谱面时时间会回退，把状态复位，不然这一局就废了。
        // 谱面开始之前 nowTime 是负数，所以先确认拿到过有效时间。
        if (has_time_ && now + 0.5f < last_time_) {
            LOGW("谱面时间回退: %.3f -> %.3f，重置打歌状态", last_time_, now);
            scheduler_.reset(sink{*this});
            reported_finished_ = false;
        }
        last_time_ = now;
        has_time_ = true;

        sink fingers{*this};
        const bool running = scheduler_.update(
            now, fingers, [this](int line) { return theta_of(line); });

        touch_controller.submit();

        if (!running && !reported_finished_) {
            reported_finished_ = true;
            const auto st = scheduler_.stats();
            LOGI("打歌结束: 手势=%zu, 放弃=%zu, 抢占=%zu", st.gestures,
                 st.dropped, st.stolen);
        }

        return running;
    }

    void clear() noexcept {
        scheduler_.reset(sink{*this});
        touch_controller.submit();
        scheduler_.clear();
        reported_finished_ = false;
        has_time_ = false;
        last_time_ = 0.f;
    }

    // 旧接口，保留兼容：新算法按事件时间推进，不再依赖固定帧率。
    // 在 create() 之前调用可以用来抬高 Tap 的最短按住时间。
    void set_fps(int fps) noexcept {
        if (fps > 0 && scheduler_.empty())
            config_.tap_hold = std::max(
                config_.tap_hold,
                clamp(1.f / static_cast<float>(fps), 0.004f, 0.1f));
    }

    // 调整打歌手感；create() 之后调用会立即重建手势。
    void set_config(const chart::config &cfg) {
        config_ = chart::sanitize(cfg);
        if (!scheduler_.empty()) {
            sink fingers{*this};
            scheduler_.configure(config_, fingers);
            touch_controller.submit();
        }
    }

    chart::config &mutable_config() noexcept { return config_; }
    const chart::config &settings() const noexcept { return config_; }

    bool finished() const noexcept { return scheduler_.finished(); }
    chart::scheduler::statistics statistics() const noexcept {
        return scheduler_.stats();
    }
    const chart::scheduler &chart() const noexcept { return scheduler_; }

  private:
    struct finger_state {
        int x = INT_MIN;
        int y = INT_MIN;
        bool down = false;
    };

    // 把世界坐标投影成屏幕坐标；点在镜头背后时返回 false。
    bool project(vec2 world, int &x, int &y) const noexcept {
        il2cpp::vector2 screen{};
        if (!level_control.backgroundCamera->try_to_screen_point(
                {world.x, world.y, 0.f}, screen))
            return false;

        if (!std::isfinite(screen.x) || !std::isfinite(screen.y))
            return false;

        x = std::clamp(static_cast<int>(std::lround(screen.x)), 0,
                       screen_w_ - 1);
        y = std::clamp(static_cast<int>(std::lround(screen.y)), 0,
                       screen_h_ - 1);
        return true;
    }

    class sink {
      public:
        explicit sink(auto_player &owner) noexcept : owner_(owner) {}

        int press(vec2 world) noexcept {
            int x = 0, y = 0;
            if (!owner_.project(world, x, y))
                return -1;

            const int slot = owner_.touch_controller.down(x, y);
            if (valid(slot))
                owner_.fingers_[slot] = {x, y, true};
            return slot;
        }

        void move(int slot, vec2 world) noexcept {
            if (!valid(slot))
                return;

            int x = 0, y = 0;
            if (!owner_.project(world, x, y))
                return;

            auto &f = owner_.fingers_[slot];
            if (f.down && f.x == x && f.y == y)
                return; // 位置没变，省掉一条无意义的移动事件

            f = {x, y, true};
            owner_.touch_controller.move(slot, x, y);
        }

        void release(int slot) noexcept {
            if (!valid(slot))
                return;

            auto &f = owner_.fingers_[slot];
            if (!f.down)
                return;

            f = {};
            owner_.touch_controller.up(slot);
        }

      private:
        static bool valid(int slot) noexcept {
            return slot >= 0 && static_cast<std::size_t>(slot) < max_fingers;
        }

        auto_player &owner_;
    };

    void begin_frame() noexcept {
        ++frame_id_;
        if (frame_id_ == 0) {
            std::fill(theta_frame_.begin(), theta_frame_.end(), 0);
            frame_id_ = 1;
        }

        auto &judge_control = level_control.judgeControl;
        judge_control->nowTime.update(accessor, judge_control.address());
    }

    void refresh_camera() noexcept {
        auto &camera = level_control.backgroundCamera;
        if (camera.address() == 0)
            return;

        // 镜头也可能在动，所以矩阵每帧重新读，而不是在 create() 里算一次。
        camera->camera->matrix.update(accessor, camera->camera.address());
    }

    // 判定线当前角度（度）。同一帧内只读一次。
    float theta_of(int line_index) noexcept {
        if (line_index < 0 ||
            static_cast<std::size_t>(line_index) >= theta_addr_.size())
            return 0.f;

        const auto i = static_cast<std::size_t>(line_index);
        if (theta_frame_[i] != frame_id_) {
            float value = 0.f;
            accessor.read(theta_addr_[i], value);
            theta_value_[i] = value;
            theta_frame_[i] = frame_id_;
        }

        return theta_value_[i];
    }

    static void append_notes(std::vector<chart::note> &out,
                             const std::vector<detail::chart_note> &src,
                             int line_index) {
        for (const auto &n : src) {
            const int kind = static_cast<int>(n.type.value());
            if (kind < 1 || kind > 4)
                continue;

            chart::note note;
            note.type = static_cast<chart::note::kind>(kind);
            note.line_index = line_index;
            note.position_x = n.positionX.value();
            note.time = n.realTime.value();
            note.duration = note.type == chart::note::kind::hold
                                ? n.holdTime.value()
                                : 0.f;
            out.push_back(note);
        }
    }

    void build() {
        auto &line_controls = *level_control.judgeControl->judgeLineControls;
        const std::size_t line_count = line_controls.array.size();

        std::vector<chart::line> lines(line_count);
        std::vector<chart::note> notes;
        notes.reserve(line_count * 32);

        theta_addr_.assign(line_count, 0);
        theta_value_.assign(line_count, 0.f);
        theta_frame_.assign(line_count, 0);

        for (std::size_t i = 0; i < line_count; ++i) {
            auto &lc = line_controls.array[i];

            theta_addr_[i] = line_controls.addrs[i] + lc.theta.offset();

            std::vector<chart::line_event> events;
            events.reserve(lc.judgeLineMoveEvents->array.size());
            for (const auto &e : lc.judgeLineMoveEvents->array)
                events.push_back({e.startTime, e.endTime - e.startTime,
                                  {e.start, e.start2}, {e.end, e.end2}});
            lines[i].set_events(std::move(events));

            append_notes(notes, lc.notesAbove->array, static_cast<int>(i));
            append_notes(notes, lc.notesBelow->array, static_cast<int>(i));
        }

        scheduler_.build(std::move(notes), std::move(lines), config_);

        const auto st = scheduler_.stats();
        LOGI("谱面读取完成: 判定线=%zu, note=%zu, 手势=%zu", line_count, st.notes,
             st.gestures);
    }

    mem::accessor accessor;
    detail::level_control level_control;

    il2cpp::_class level_control_class;
    std::uintptr_t il2cpp_base = 0;

    chart::config config_{};
    chart::scheduler scheduler_;

    std::vector<std::uintptr_t> theta_addr_;
    std::vector<float> theta_value_;
    std::vector<std::uint32_t> theta_frame_;
    std::uint32_t frame_id_ = 1;

    std::array<finger_state, max_fingers> fingers_{};

    int screen_w_ = 1;
    int screen_h_ = 1;

    float last_time_ = 0.f;
    bool has_time_ = false;
    bool reported_finished_ = false;

    touch::touch_controller touch_controller;
};

} // namespace ap
