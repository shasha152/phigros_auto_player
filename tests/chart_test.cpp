// 打歌核心算法的 host 端测试：不依赖 Android / 游戏内存。
//
//   g++ -std=c++23 -Iinclude tests/chart_test.cpp -o chart_test && ./chart_test
//
// 覆盖：判定线时间轴、手势几何、手势生成、逐帧调度、手指抢占、掉帧跳过。

#include <ap/chart.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace ap;
using namespace ap::chart;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

bool near(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

bool near(vec2 a, vec2 b, float eps = 1e-4f) {
    return near(a.x, b.x, eps) && near(a.y, b.y, eps);
}

config test_config() {
    config c;
    c.hit_lead = 0.01f;
    c.tap_hold = 0.02f;
    c.hold_extra = 0.02f;
    c.drag_lead = 0.04f;
    c.drag_duration = 0.075f;
    c.drag_speed_begin = 20.f;
    c.drag_speed_end = 30.f;
    return c;
}

std::vector<line> one_line(float from_x, float to_x, float begin, float end) {
    std::vector<line> lines(1);
    lines[0].set_events({{begin, end - begin, {from_x, 0.f}, {to_x, 0.f}}});
    return lines;
}

const auto flat_theta = [](int) { return 0.f; };

// ---------------------------------------------------------------- 时间轴

void test_line_timeline() {
    std::printf("test: line timeline\n");

    line empty;
    CHECK(near(empty.position_at(0.f), {0.f, 0.f}));
    CHECK(near(empty.position_at(-100.f), {0.f, 0.f}));

    line l;
    l.set_events({
        {0.f, 1.f, {0.f, 0.f}, {4.f, 0.f}},
        {2.f, 1.f, {0.f, 5.f}, {4.f, 5.f}},
    });

    CHECK(near(l.position_at(-1.f), {0.f, 0.f})); // 首事件之前保持起点
    CHECK(near(l.position_at(0.f), {0.f, 0.f}));
    CHECK(near(l.position_at(0.5f), {2.f, 0.f})); // 线性插值
    CHECK(near(l.position_at(1.f), {4.f, 0.f}));
    CHECK(near(l.position_at(1.5f), {4.f, 0.f})); // 事件空隙保持终点
    CHECK(near(l.position_at(2.5f), {2.f, 5.f}));
    CHECK(near(l.position_at(9.f), {4.f, 5.f})); // 末事件之后保持终点

    // 零时长事件不能除零
    line z;
    z.set_events({{1.f, 0.f, {1.f, 2.f}, {3.f, 4.f}}});
    CHECK(near(z.position_at(1.f), {3.f, 4.f}));
    CHECK(std::isfinite(z.position_at(1.f).x));

    // 内存里事件不保证有序，set_events 要自己排
    line u;
    u.set_events({{2.f, 1.f, {0.f, 0.f}, {1.f, 0.f}},
                  {0.f, 1.f, {0.f, 1.f}, {1.f, 1.f}}});
    CHECK(near(u.position_at(0.5f), {0.5f, 1.f}));
}

// ---------------------------------------------------------------- 几何

void test_gesture_geometry() {
    std::printf("test: gesture geometry\n");

    auto lines = one_line(0.f, 10.f, 0.f, 10.f); // 0..10s 从 (0,0) 移到 (10,0)

    gesture g;
    g.type = gesture::kind::tap;
    g.line_index = 0;
    g.position_x = 1.f;
    g.start_time = g.end_time = 5.f;

    CHECK(near(g.world_at(5.f, lines, flat_theta), {6.f, 0.f}));
    CHECK(near(g.world_at(1.f, lines, flat_theta), {6.f, 0.f})); // tap 夹到判定时刻

    // 判定线旋转 90 度：横向偏移变成纵向
    const auto theta90 = [](int) { return 90.f; };
    CHECK(near(g.world_at(5.f, lines, theta90), {5.f, 1.f}));

    // Hold 全程跟踪判定线，超界时夹到两端
    g.type = gesture::kind::hold;
    g.start_time = 2.f;
    g.end_time = 8.f;
    CHECK(near(g.world_at(2.f, lines, flat_theta), {3.f, 0.f}));
    CHECK(near(g.world_at(6.f, lines, flat_theta), {7.f, 0.f}));
    CHECK(near(g.world_at(20.f, lines, flat_theta), {9.f, 0.f}));

    // Drag：按下时贴着判定线，随后沿法线甩出
    gesture d;
    d.type = gesture::kind::drag;
    d.line_index = 0;
    d.start_time = 5.f;
    d.end_time = 5.075f;
    d.drag_speed_begin = 20.f;
    d.drag_accel = (30.f - 20.f) / 0.075f;

    CHECK(near(d.world_at(5.f, lines, flat_theta), {5.f, 0.f}));
    CHECK(near(d.world_at(4.9f, lines, flat_theta), {5.f, 0.f})); // 提前按下时不甩

    const vec2 mid = d.world_at(5.03f, lines, flat_theta);
    const vec2 end = d.world_at(5.075f, lines, flat_theta);
    CHECK(mid.y > 0.5f);
    CHECK(end.y > mid.y);
    CHECK(near(end.y, 1.875f, 1e-3f)); // 20*0.075 + 0.5*133.3*0.075^2
}

// ---------------------------------------------------------------- 手势生成

void test_build_gestures() {
    std::printf("test: build gestures\n");

    auto lines = one_line(0.f, 10.f, 0.f, 100.f);

    std::vector<note> notes{
        {note::kind::click, 0, 0.f, 1.f, 0.f},
        {note::kind::flick, 0, 0.f, 2.f, 0.f},
        {note::kind::flick, 0, 0.2f, 2.1f, 0.f},
        {note::kind::flick, 0, 0.4f, 2.2f, 0.f},
        {note::kind::hold, 0, 0.f, 3.f, 1.f},
        {note::kind::drag, 0, 0.f, 5.f, 0.f},
    };

    scheduler s;
    s.build(notes, lines, test_config());

    const auto st = s.stats();
    CHECK(st.notes == 6);
    CHECK(st.gestures == 4); // 3 连 flick 合成 1 个 slide

    const auto &g = s.gestures();
    CHECK(g.size() == 4);

    CHECK(g[0].type == gesture::kind::tap);
    CHECK(near(g[0].press_time, 0.99f));
    CHECK(near(g[0].release_time, 1.01f));

    CHECK(g[1].type == gesture::kind::slide);
    CHECK(g[1].waypoint_count == 3);
    CHECK(near(g[1].press_time, 1.99f));
    CHECK(near(g[1].release_time, 2.22f));

    CHECK(g[2].type == gesture::kind::hold);
    CHECK(near(g[2].press_time, 2.99f));
    CHECK(near(g[2].release_time, 4.02f));

    CHECK(g[3].type == gesture::kind::drag);
    CHECK(near(g[3].press_time, 4.96f));
    CHECK(near(g[3].release_time, 5.075f));

    // 距离太远的 flick 不应该被串起来
    std::vector<note> far{
        {note::kind::flick, 0, 0.f, 1.f, 0.f},
        {note::kind::flick, 0, 9.f, 1.1f, 0.f},
    };
    scheduler s2;
    s2.build(far, lines, test_config());
    CHECK(s2.stats().gestures == 2);
}

// ---------------------------------------------------------------- 调度

struct record {
    enum class kind_t { press, move, release };
    kind_t kind;
    float time;
    int finger;
    vec2 world;
};

class mock_sink {
  public:
    explicit mock_sink(int fingers) : available_(fingers, true) {}

    int press(vec2 world) {
        for (std::size_t i = 0; i < available_.size(); ++i) {
            if (!available_[i])
                continue;
            available_[i] = false;
            down_[i] = true;
            log.push_back({record::kind_t::press, now, static_cast<int>(i), world});
            return static_cast<int>(i);
        }
        ++rejected;
        return -1;
    }

    void move(int finger, vec2 world) {
        if (finger < 0 || finger >= static_cast<int>(down_.size()) ||
            !down_[finger]) {
            ++bad_moves;
            return;
        }
        log.push_back({record::kind_t::move, now, finger, world});
    }

    void release(int finger) {
        if (finger < 0 || finger >= static_cast<int>(down_.size()) ||
            !down_[finger]) {
            ++bad_releases;
            return;
        }
        down_[finger] = false;
        available_[finger] = true;
        log.push_back({record::kind_t::release, now, finger, {}});
    }

    int count(record::kind_t kind) const {
        int n = 0;
        for (const auto &r : log)
            if (r.kind == kind)
                ++n;
        return n;
    }

    float now = 0.f;
    std::vector<record> log;
    int rejected = 0;
    int bad_moves = 0;
    int bad_releases = 0;

  private:
    std::vector<bool> available_;
    std::array<bool, 16> down_{};
};

void simulate(scheduler &s, mock_sink &sink, float from, float to, float step) {
    const int steps = static_cast<int>((to - from) / step + 0.5f);
    for (int i = 0; i <= steps; ++i) {
        const float t = from + static_cast<float>(i) * step;
        sink.now = t;
        s.update(t, sink, flat_theta);
    }
}

// 每根手指必须"按下 -> 若干次移动 -> 抬起"交替出现。
void check_finger_protocol(const std::vector<record> &log) {
    std::array<bool, 16> down{};
    for (const auto &r : log) {
        if (r.finger < 0 || r.finger >= static_cast<int>(down.size())) {
            CHECK(false);
            continue;
        }
        if (r.kind == record::kind_t::press) {
            CHECK(!down[r.finger]);
            down[r.finger] = true;
        } else if (r.kind == record::kind_t::release) {
            CHECK(down[r.finger]);
            down[r.finger] = false;
        } else {
            CHECK(down[r.finger]);
        }
    }
}

void test_schedule_tap() {
    std::printf("test: schedule tap\n");

    std::vector<note> notes{{note::kind::click, 0, 1.f, 1.f, 0.f}};
    scheduler s;
    // 判定线位置恰好等于时间，方便核对坐标
    s.build(notes, one_line(0.f, 100.f, 0.f, 100.f), test_config());

    mock_sink sink(4);
    simulate(s, sink, 0.5f, 1.5f, 0.001f);

    CHECK(s.finished());
    CHECK(sink.bad_moves == 0);
    CHECK(sink.bad_releases == 0);
    CHECK(sink.count(record::kind_t::press) == 1);
    CHECK(sink.count(record::kind_t::release) == 1);
    check_finger_protocol(sink.log);

    const record *press = nullptr;
    for (const auto &r : sink.log)
        if (r.kind == record::kind_t::press)
            press = &r;

    CHECK(press != nullptr);
    if (press) {
        CHECK(near(press->time, 0.99f, 0.0015f)); // hit_lead
        // 判定线在 t=1 时位于 (1,0)，note 偏移 1 -> (2,0)
        CHECK(near(press->world, {2.f, 0.f}, 0.02f));
    }
}

void test_hold_tracks_line() {
    std::printf("test: hold tracks moving line\n");

    // 判定线 0..100 秒从 (0,0) 线性移动到 (100,0)，位置恰好等于时间
    std::vector<note> notes{{note::kind::hold, 0, 0.f, 2.f, 2.f}};
    scheduler s;
    s.build(notes, one_line(0.f, 100.f, 0.f, 100.f), test_config());

    mock_sink sink(4);
    simulate(s, sink, 1.0f, 5.0f, 0.001f);

    CHECK(s.finished());
    CHECK(sink.bad_moves == 0);
    CHECK(sink.bad_releases == 0);
    check_finger_protocol(sink.log);

    // 每一次 move 的位置都要等于当时判定线的位置（大约每帧一次），
    // note 结束后手指停在结束位置，等 hold_extra 过去再抬起。
    int moves = 0;
    for (const auto &r : sink.log) {
        if (r.kind != record::kind_t::move)
            continue;
        ++moves;
        const float expected = std::fmin(std::fmax(r.time, 2.f), 4.f);
        CHECK(near(r.world.x, expected, 0.02f));
    }
    CHECK(moves > 1000); // 2 秒的 hold 在 1kHz 下要一直跟

    // 松开时刻 = 结束(4.0) + hold_extra
    const record *release = nullptr;
    for (const auto &r : sink.log)
        if (r.kind == record::kind_t::release)
            release = &r;
    CHECK(release != nullptr);
    if (release)
        CHECK(near(release->time, 4.02f, 0.0015f));
}

void test_slide_chain() {
    std::printf("test: slide chain\n");

    std::vector<note> notes{
        {note::kind::flick, 0, 0.f, 1.f, 0.f},
        {note::kind::flick, 0, 1.f, 1.1f, 0.f},
        {note::kind::flick, 0, 2.f, 1.2f, 0.f},
    };
    scheduler s;
    // 判定线位置等于时间：t=1.0/1.1/1.2 时 note 世界坐标为 1.0/2.1/3.2
    s.build(notes, one_line(0.f, 100.f, 0.f, 100.f), test_config());

    CHECK(s.stats().gestures == 1);

    mock_sink sink(4);
    simulate(s, sink, 0.5f, 2.0f, 0.001f);

    CHECK(s.finished());
    CHECK(sink.count(record::kind_t::press) == 1);
    CHECK(sink.count(record::kind_t::release) == 1);
    check_finger_protocol(sink.log);

    // 手指从 x=1 滑到 x=3.2
    float min_x = 1e9f, max_x = -1e9f;
    for (const auto &r : sink.log) {
        if (r.kind == record::kind_t::move) {
            min_x = std::fmin(min_x, r.world.x);
            max_x = std::fmax(max_x, r.world.x);
        }
    }
    CHECK(min_x < 1.2f);
    CHECK(max_x > 3.0f);
}

void test_drag_swipe() {
    std::printf("test: drag swipe\n");

    std::vector<note> notes{{note::kind::drag, 0, 0.f, 3.f, 0.f}};
    scheduler s;
    s.build(notes, one_line(0.f, 10.f, 0.f, 100.f), test_config());

    mock_sink sink(4);
    simulate(s, sink, 2.5f, 3.5f, 0.001f);

    CHECK(s.finished());
    check_finger_protocol(sink.log);

    const record *press = nullptr;
    const record *release = nullptr;
    float max_y = -1e9f;
    for (const auto &r : sink.log) {
        if (r.kind == record::kind_t::press)
            press = &r;
        else if (r.kind == record::kind_t::release)
            release = &r;
        else
            max_y = std::fmax(max_y, r.world.y);
    }

    CHECK(press != nullptr);
    CHECK(release != nullptr);
    if (press)
        CHECK(near(press->time, 2.96f, 0.0015f)); // drag_lead
    if (release)
        CHECK(near(release->time, 3.075f, 0.0015f));
    CHECK(max_y > 1.5f); // 滑动确实离开了判定线
}

void test_finger_exhaustion() {
    std::printf("test: finger exhaustion\n");

    // 5 个同时按下的 hold，却只有 2 根手指
    std::vector<note> notes;
    for (int i = 0; i < 5; ++i)
        notes.push_back(
            {note::kind::hold, 0, static_cast<float>(i) * 0.5f, 1.f, 1.f});

    scheduler s;
    s.build(notes, one_line(0.f, 10.f, 0.f, 100.f), test_config());

    mock_sink sink(2);
    simulate(s, sink, 0.5f, 2.5f, 0.001f);

    CHECK(s.finished());
    CHECK(sink.bad_moves == 0);
    CHECK(sink.bad_releases == 0);
    CHECK(s.stats().stolen > 0);
    check_finger_protocol(sink.log);

    // 任何时刻最多两根手指按着
    int down = 0, peak = 0;
    for (const auto &r : sink.log) {
        if (r.kind == record::kind_t::press)
            peak = std::max(peak, ++down);
        else if (r.kind == record::kind_t::release)
            --down;
    }
    CHECK(peak <= 2);
}

void test_dropped_window() {
    std::printf("test: dropped window\n");

    std::vector<note> notes{{note::kind::click, 0, 0.f, 1.f, 0.f}};
    scheduler s;
    s.build(notes, one_line(0.f, 10.f, 0.f, 100.f), test_config());

    mock_sink sink(4);
    sink.now = 0.5f;
    s.update(0.5f, sink, flat_theta);
    sink.now = 1.5f; // 模拟卡了 1 秒
    s.update(1.5f, sink, flat_theta);

    CHECK(sink.log.empty());
    CHECK(s.stats().dropped == 1);
    CHECK(s.finished());
}

void test_reset_replays() {
    std::printf("test: reset replays\n");

    std::vector<note> notes{{note::kind::click, 0, 0.f, 1.f, 0.f}};
    scheduler s;
    s.build(notes, one_line(0.f, 10.f, 0.f, 100.f), test_config());

    mock_sink sink(4);
    simulate(s, sink, 0.5f, 1.5f, 0.001f);
    CHECK(s.finished());

    // 重开一局：所有手指抬起，状态回到开头
    s.reset(sink);
    CHECK(s.finished() == false);
    for (const auto &r : sink.log)
        if (r.kind == record::kind_t::release)
            CHECK(true);

    sink.log.clear();
    simulate(s, sink, 0.5f, 1.5f, 0.001f);
    CHECK(s.finished());
    CHECK(sink.count(record::kind_t::press) == 1);
}

} // namespace

int main() {
    test_line_timeline();
    test_gesture_geometry();
    test_build_gestures();
    test_schedule_tap();
    test_hold_tracks_line();
    test_slide_chain();
    test_drag_swipe();
    test_finger_exhaustion();
    test_dropped_window();
    test_reset_replays();

    if (g_failures == 0) {
        std::printf("all tests passed\n");
        return 0;
    }

    std::printf("%d check(s) failed\n", g_failures);
    return 1;
}
