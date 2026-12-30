// alamo_game_present_latency_tests (#1933, Simulation 16, data-free):
// Tests PresentLatencyTracker end-to-end correlation, percentiles, sim-display phase,
// refusal accounting, missing present_wait2 fallback, swapchain pause/retire,
// bounded queue overflow, CSV output, and prompt stop_and_join(); #2009 the spacing of frames on screen and of the motion they draw.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../app/motion_clock.hpp"
#include "../app/present_latency.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

namespace {

using ::alamo::test::g_fail;
using alamo::game::PresentLatencySample;
using alamo::game::PresentLatencySummary;
using alamo::game::PresentLatencyTracker;

constexpr int64_t kMs = 1'000'000LL;

bool near(double a, double b, double eps = 1e-3) {
    return std::fabs(a - b) <= eps;
}

bool wait_until_completed(const PresentLatencyTracker& tracker, size_t target_completed, int timeout_ms = 2000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        const PresentLatencySummary s = tracker.summary();
        if (s.completed_display_samples + s.missing_display_samples >= target_completed) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

void test_full_correlation_percentiles_and_phase() {
    alamo::test::section("full_correlation_percentiles_and_phase");
    PresentLatencyTracker tracker;

    std::atomic<int64_t> fake_now{0};
    tracker.set_clock([&fake_now] { return fake_now.load(); });
    tracker.start([](uint64_t /*swapchain_gen*/, uint64_t /*present_id*/, uint64_t /*timeout_ns*/, bool& out_retired) {
        out_retired = false;
        return true;
    });

    // 5 frames with known publish-to-display latencies: 10, 20, 30, 40, 50 ms
    // and input-to-display latencies: 15, 25, 35, 45, 55 ms.
    // Wait synchronously per frame so fake_now matches each frame deterministically.
    const int64_t base = 1'000 * kMs;
    for (uint64_t i = 1; i <= 5; ++i) {
        const int64_t pub_ms = static_cast<int64_t>(i * 10);
        const int64_t enqueue_ns = base + static_cast<int64_t>(i * 100) * kMs;
        const int64_t pub_ns = enqueue_ns + 5 * kMs;
        const int64_t submit_ns = pub_ns + 2 * kMs;
        const int64_t present_ns = pub_ns + 3 * kMs;
        const int64_t display_ns = pub_ns + pub_ms * kMs;

        fake_now.store(display_ns);
        tracker.record_request_enqueued(i, enqueue_ns, i);
        tracker.record_request_scheduled(i, i * 10);
        tracker.record_tick_published(i * 10, pub_ns);
        tracker.record_frame_presented(i, 1, i, i * 10, submit_ns, present_ns, true);
        CHECK(wait_until_completed(tracker, i));
    }

    tracker.stop_and_join();

    const PresentLatencySummary s = tracker.summary();
    CHECK(s.total_frames == 5);
    CHECK(s.completed_display_samples == 5);
    CHECK(s.missing_display_samples == 0);
    CHECK(s.request_samples == 5);
    CHECK(s.refusals == 0);
    CHECK(s.dropped_frames == 0);
    CHECK(s.used_present_wait2);

    // Nearest-rank percentiles on [10, 20, 30, 40, 50] -> p50=30, p95=50, p99=50
    CHECK(near(s.publish_to_display_p50_ms, 30.0));
    CHECK(near(s.publish_to_display_p95_ms, 50.0));
    CHECK(near(s.publish_to_display_p99_ms, 50.0));
    // Nearest-rank percentiles on [15, 25, 35, 45, 55] -> p50=35, p95=55, p99=55
    CHECK(near(s.input_to_display_p50_ms, 35.0));
    CHECK(near(s.input_to_display_p95_ms, 55.0));
    CHECK(near(s.input_to_display_p99_ms, 55.0));

    const std::vector<PresentLatencySample> rows = tracker.samples();
    CHECK(rows.size() == 5);
    // Frame 4: publish_to_display_ms = 40.0 ms -> modulo 33.3333 ms = 6.6667 ms
    CHECK(rows[3].frame == 4 && rows[3].request_id == 4);
    CHECK(near(rows[3].publish_to_display_ms, 40.0));
    CHECK(near(rows[3].present_to_display_ms, 37.0));
    CHECK(near(rows[3].input_to_display_ms, 45.0));
    CHECK(near(rows[3].sim_display_phase_ms, std::fmod(40.0, 1000.0 / 30.0)));
    CHECK(rows[3].used_present_wait2);

    const std::string text = tracker.format_summary();
    CHECK(text.find("present_wait2=true") != std::string::npos);
    CHECK(text.find("frames=5") != std::string::npos);
}

void test_refusal_accounting() {
    alamo::test::section("refusal_accounting");
    PresentLatencyTracker tracker;
    tracker.set_clock([] { return 200 * kMs; });
    tracker.start([](uint64_t, uint64_t, uint64_t, bool& out_retired) {
        out_retired = false;
        return true;
    });

    // Request 42 is enqueued, scheduled, then refused -> must produce zero fake display samples.
    tracker.record_request_enqueued(42, 100 * kMs, 1);
    tracker.record_request_scheduled(42, 5);
    tracker.record_request_refused(42);

    tracker.record_tick_published(5, 150 * kMs);
    tracker.record_frame_presented(1, 1, 1, 5, 160 * kMs, 165 * kMs, true);
    CHECK(wait_until_completed(tracker, 1));
    tracker.stop_and_join();

    const PresentLatencySummary s = tracker.summary();
    CHECK(s.refusals == 1);
    CHECK(s.request_samples == 0);
    CHECK(s.completed_display_samples == 1);
    const std::vector<PresentLatencySample> rows = tracker.samples();
    CHECK(rows.size() == 1 && rows[0].request_id == 0 && rows[0].enqueue_ns == 0);
}

void test_fallback_without_present_wait2() {
    alamo::test::section("fallback_without_present_wait2");
    PresentLatencyTracker tracker;
    std::atomic<int> wait_calls{0};
    tracker.start([&wait_calls](uint64_t, uint64_t, uint64_t, bool& out_retired) {
        ++wait_calls;
        out_retired = false;
        return true;
    });

    tracker.record_request_enqueued(7, 100 * kMs, 1);
    tracker.record_request_scheduled(7, 3);
    tracker.record_tick_published(3, 110 * kMs);
    tracker.record_frame_presented(1, 1, 1, 3, 112 * kMs, 115 * kMs, false);
    tracker.stop_and_join();

    const PresentLatencySummary s = tracker.summary();
    CHECK(wait_calls.load() == 0);
    CHECK(s.total_frames == 1);
    CHECK(s.completed_display_samples == 0);
    CHECK(s.missing_display_samples == 1);
    CHECK(s.request_samples == 0);
    CHECK(!s.used_present_wait2);

    const std::vector<PresentLatencySample> rows = tracker.samples();
    CHECK(rows.size() == 1);
    CHECK(rows[0].display_complete_ns == 0);
    CHECK(rows[0].publish_to_display_ms == 0.0);
    CHECK(rows[0].present_to_display_ms == 0.0);
    CHECK(rows[0].input_to_display_ms == 0.0);
    CHECK(!rows[0].used_present_wait2);
}

void test_swapchain_pause_and_retired_waits() {
    alamo::test::section("swapchain_pause_and_retired_waits");
    PresentLatencyTracker tracker;
    tracker.set_clock([] { return 500 * kMs; });

    std::atomic<uint64_t> active_gen{1};
    tracker.start([&active_gen](uint64_t swapchain_gen, uint64_t, uint64_t, bool& out_retired) {
        if (swapchain_gen != active_gen.load()) {
            out_retired = true;
            return false;
        }
        out_retired = false;
        return true;
    });

    // Stale generation wait returns out_retired = true.
    tracker.record_tick_published(1, 480 * kMs);
    tracker.record_frame_presented(1, 0, 1, 1, 482 * kMs, 485 * kMs, true);
    CHECK(wait_until_completed(tracker, 1));

    // Pause before swapchain recreate, then bump generation and present a valid frame.
    tracker.pause_for_swapchain_change();
    active_gen.store(2);
    tracker.record_tick_published(2, 480 * kMs);
    tracker.record_frame_presented(2, 2, 1, 2, 482 * kMs, 485 * kMs, true);
    CHECK(wait_until_completed(tracker, 2));
    tracker.stop_and_join();

    const PresentLatencySummary s = tracker.summary();
    CHECK(s.total_frames == 2);
    CHECK(s.missing_display_samples == 1);
    CHECK(s.completed_display_samples == 1);
    CHECK(s.used_present_wait2);
    const std::vector<PresentLatencySample> rows = tracker.samples();
    CHECK(rows.size() == 2);
    CHECK(rows[0].swapchain_gen == 0 && rows[0].display_complete_ns == 0);
    CHECK(rows[1].swapchain_gen == 2 && rows[1].display_complete_ns == 500 * kMs);
}

void test_bounded_queue_drops_oldest() {
    alamo::test::section("bounded_queue_drops_oldest");
    PresentLatencyTracker tracker;
    // Do not start watcher so all frames remain pending.
    for (uint64_t i = 1; i <= PresentLatencyTracker::kMaxPending + 10; ++i) {
        tracker.record_frame_presented(i, 1, i, i, 10 * kMs, 11 * kMs, true);
    }
    tracker.stop_and_join();

    const PresentLatencySummary s = tracker.summary();
    CHECK(s.total_frames == PresentLatencyTracker::kMaxPending + 10);
    CHECK(s.dropped_frames == 10);
    CHECK(s.missing_display_samples == PresentLatencyTracker::kMaxPending);
    CHECK(s.completed_display_samples == 0);
}

void test_write_csv_exact_header_and_rows() {
    alamo::test::section("write_csv_exact_header_and_rows");
    PresentLatencyTracker tracker;
    tracker.set_clock([] { return 120 * kMs; });
    tracker.start([](uint64_t, uint64_t, uint64_t, bool& out_retired) {
        out_retired = false;
        return true;
    });

    tracker.record_request_enqueued(9, 90 * kMs, 2);
    tracker.record_request_scheduled(9, 4);
    tracker.record_tick_published(4, 100 * kMs);
    tracker.record_frame_presented(1, 1, 1, 4, 102 * kMs, 105 * kMs, true, {true, 3.5, 33.0});
    CHECK(wait_until_completed(tracker, 1));
    tracker.record_frame_presented(2, 1, 2, 4, 112 * kMs, 115 * kMs, false);
    tracker.stop_and_join();

    const std::filesystem::path csv_path = std::filesystem::path(alamo::test::artifact_dir()) / "present_latency_test.csv";
    CHECK(tracker.write_csv(csv_path.string()));

    const std::string content = alamo::test::read_file(csv_path);
    std::istringstream iss(content);
    std::string header, row1, row2, extra;
    CHECK(static_cast<bool>(std::getline(iss, header)));
    CHECK(static_cast<bool>(std::getline(iss, row1)));
    CHECK(static_cast<bool>(std::getline(iss, row2)));
    CHECK(!std::getline(iss, extra));

    const std::string want_header =
        "frame,swapchain_gen,present_id,sim_tick,pub_completed_ns,submit_ns,present_call_ns,"
        "display_complete_ns,publish_to_display_ms,present_to_display_ms,request_id,enqueue_ns,"
        "input_to_display_ms,sim_display_phase_ms,used_present_wait2,steady,drawn_tick,tick_period_ms";
    CHECK(header == want_header);
    CHECK(row1.rfind("1,1,1,4,", 0) == 0);
    CHECK(row1.ends_with(",1,1,3.5000,33.0000"));
    CHECK(row2.rfind("2,1,2,4,", 0) == 0);
    CHECK(row2.ends_with(",0,0,-1.0000,0.0000"));
}

// #2009 One frame shown at each of `display_ms`, drawing the sim tick beside it, through the tracker's clock.
struct Shown {
    double display_ms = 0.0, tick = -1.0;
    bool steady = true;
    double period_ms = 10.0;
};
PresentLatencySummary summary_of(const std::vector<Shown>& frames, uint32_t refresh_hz) {
    PresentLatencyTracker tracker;
    std::atomic<int64_t> now{0};
    tracker.set_clock([&now] { return now.load(); });
    tracker.set_refresh_hz(refresh_hz);
    tracker.start([](uint64_t, uint64_t, uint64_t, bool& out_retired) {
        out_retired = false;
        return true;
    });
    for (size_t i = 0; i < frames.size(); ++i) {
        now.store(static_cast<int64_t>(frames[i].display_ms * 1e6));
        tracker.record_frame_presented(i, 1, i + 1, 0, 1, 2, true, {frames[i].steady, frames[i].tick, frames[i].period_ms});
        CHECK(wait_until_completed(tracker, i + 1));
    }
    tracker.stop_and_join();
    CHECK(tracker.format_summary().find("\ndisplay_intervals: refresh_hz=" + std::to_string(refresh_hz) + " count=") != std::string::npos);
    return tracker.summary();
}

void test_display_intervals() {
    alamo::test::section("display_intervals");
    // 50 Hz: even, even, one refresh shown again, one frame replaced 1 ms later, then the rest of that refresh.
    const PresentLatencySummary s =
        summary_of({{1000, 10}, {1020, 12}, {1040, 14}, {1080, 17}, {1081, 18.1}, {1100, 20}}, 50);
    CHECK(s.refresh_hz == 50 && s.intervals.count == 5);
    CHECK(near(s.intervals.mean_ms, 20.0) && near(s.intervals.stddev_ms, std::sqrt((400.0 + 361.0 + 1.0) / 5.0)));
    CHECK(near(s.intervals.p99_ms, 40.0) && near(s.intervals.max_ms, 40.0));
    CHECK(s.intervals.repeated_refreshes == 1 && s.intervals.replaced_frames == 1);
    // The sim time drawn moved by 20, 20, 30, 11, 19 ms: off by 0, 0, -10, 10, 0.
    CHECK(s.intervals.motion_count == 5 && near(s.intervals.motion_stddev_ms, std::sqrt(200.0 / 5.0)));
    CHECK(near(s.intervals.motion_p99_ms, 10.0) && near(s.intervals.motion_max_ms, 10.0));

    // Loads do not count, nor the step out of one; without a tick there is no motion figure; an unknown refresh rate
    // gives no refresh counts.
    const PresentLatencySummary load = summary_of({{1000, -1, false}, {1900, -1, false}, {2000}, {2010}, {2040}}, 0);
    CHECK(load.intervals.count == 2 && near(load.intervals.mean_ms, 20.0) && near(load.intervals.max_ms, 30.0));
    CHECK(load.intervals.repeated_refreshes == 0 && load.intervals.replaced_frames == 0 && load.intervals.motion_count == 0);

    // A change of game speed is no jump in the motion: that pair has no motion figure.
    const PresentLatencySummary faster = summary_of({{1000, 3000}, {1010, 3001}, {1020, 3003, true, 5.0}, {1030, 3005, true, 5.0}}, 100);
    CHECK(faster.intervals.count == 3 && faster.intervals.motion_count == 2 && near(faster.intervals.motion_max_ms, 0.0));

    // A frame without a display time, and a new swapchain, break the chain.
    std::vector<PresentLatencySample> rows(6);
    for (size_t i = 0; i < rows.size(); ++i) {
        rows[i].present_id = i + 1;
        rows[i].swapchain_gen = i < 4 ? 1 : 2;
        rows[i].display_complete_ns = static_cast<int64_t>(1000 + 10 * i) * kMs;
        rows[i].motion.steady = true;
    }
    rows[1].display_complete_ns = 0;
    CHECK(alamo::game::display_intervals(rows, 100).count == 2);  // 3 -> 4 and 5 -> 6
    CHECK(alamo::game::display_intervals({}, 100).count == 0);
}

// #2009 A 144 Hz display (6.94 ms) with a tick on the first frame at least 33 ms after the last: every 5 frames.
void test_motion_clock_draws_even_steps() {
    alamo::test::section("motion_clock_draws_even_steps");
    using namespace std::chrono;
    alamo_game_app::MotionClock clock;
    const steady_clock::time_point t0 = steady_clock::time_point{} + hours(1);
    clock.begin_frame(t0);
    CHECK(clock.alpha(33.0) == 1.0f && clock.tick_interval_ms() == 0.0);  // no tick yet
    CHECK(clock.now_ns() == static_cast<uint64_t>(duration_cast<nanoseconds>(t0.time_since_epoch()).count()));
    clock.restart();
    double ticks = 0.0, before = 0.0;
    for (int frame = 1; frame <= 40; ++frame) {
        clock.begin_frame(t0 + microseconds(6944 * frame));
        if (frame % 5 == 0) {
            clock.tick();
            ++ticks;
        }
        const double drawn = ticks + static_cast<double>(clock.alpha(33.0));
        if (frame > 5) CHECK(near(drawn - before, 0.2));  // a fifth of a tick each frame, across the ticks too
        before = drawn;
    }
    CHECK(near(clock.tick_interval_ms(), 34.72));
    clock.begin_frame(t0 + seconds(5));  // a stall: held at the last tick, not past it
    CHECK(clock.alpha(33.0) == 1.0f);
    clock.tick();
    clock.begin_frame(t0 + seconds(5) + milliseconds(33));  // the stall is no tick interval: two periods at most
    CHECK(near(clock.alpha(33.0), 0.5));
    clock.restart();
    CHECK(clock.alpha(33.0) == 1.0f);
}

void test_stop_and_join_wakes_blocked_watcher() {
    alamo::test::section("stop_and_join_wakes_blocked_watcher");
    PresentLatencyTracker tracker;
    std::mutex m;
    std::condition_variable cv;
    bool entered = false;

    tracker.start([&m, &cv, &entered](uint64_t, uint64_t, uint64_t timeout_ns, bool& out_retired) {
        {
            std::lock_guard<std::mutex> lk(m);
            entered = true;
        }
        cv.notify_all();
        // Honor timeout_ns like vkWaitForPresent2KHR; never mark displayed.
        std::this_thread::sleep_for(std::chrono::nanoseconds(std::min<uint64_t>(timeout_ns, 5'000'000ull)));
        out_retired = false;
        return false;
    });

    tracker.record_frame_presented(1, 1, 1, 1, 10 * kMs, 11 * kMs, true);
    {
        std::unique_lock<std::mutex> lk(m);
        CHECK(cv.wait_for(lk, std::chrono::seconds(2), [&entered] { return entered; }));
    }

    const auto t0 = std::chrono::steady_clock::now();
    tracker.stop_and_join();
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(elapsed_ms < 2000);

    const PresentLatencySummary s = tracker.summary();
    CHECK(s.total_frames == 1);
    CHECK(s.completed_display_samples == 0);
    CHECK(s.missing_display_samples == 1);
}

// #1934: Independent land skirmish latency & immediate local feedback correlation test.
void test_land_skirmish_latency_and_immediate_feedback_1934() {
    alamo::test::section("land_skirmish_latency_and_immediate_feedback_1934");
    PresentLatencyTracker land_tracker;
    std::atomic<int64_t> fake_now{0};
    land_tracker.set_clock([&fake_now] { return fake_now.load(); });
    land_tracker.start([](uint64_t, uint64_t, uint64_t, bool& out_retired) {
        out_retired = false;
        return true;
    });

    // Simulate a 30 Hz land skirmish: local infantry select + move admitted while frames present independently.
    const int64_t base = 5'000 * kMs;
    const uint64_t land_req_id = 101;
    const int64_t enqueue_ns = base + 2 * kMs;          // immediate local feedback on input frame 1
    const int64_t effect_pub_ns = base + 33 * kMs;      // tick 1 published at +33 ms
    const int64_t display_f1_ns = base + 12 * kMs;      // frame 1 displays immediate local flash (tick 0)
    const int64_t display_f2_ns = base + 42 * kMs;      // frame 2 displays authoritative tick 1

    fake_now.store(display_f1_ns);
    land_tracker.record_request_enqueued(land_req_id, enqueue_ns, /*input_frame=*/1);
    land_tracker.record_tick_published(0, base);
    land_tracker.record_frame_presented(1, 1, 1, 0, base + 4 * kMs, base + 5 * kMs, true);
    CHECK(wait_until_completed(land_tracker, 1));

    // Owner admits request for tick 1, publishes tick 1, frame 2 presents tick 1.
    fake_now.store(display_f2_ns);
    land_tracker.record_request_scheduled(land_req_id, 1);
    land_tracker.record_tick_published(1, effect_pub_ns);
    land_tracker.record_frame_presented(2, 1, 2, 1, effect_pub_ns + 2 * kMs, effect_pub_ns + 3 * kMs, true);
    CHECK(wait_until_completed(land_tracker, 2));

    land_tracker.stop_and_join();

    const PresentLatencySummary s = land_tracker.summary();
    CHECK(s.total_frames == 2);
    CHECK(s.completed_display_samples == 2);
    CHECK(s.request_samples == 1);
    CHECK(s.refusals == 0);
    // Input-to-display for land_req_id: 42 ms - 2 ms = 40 ms.
    CHECK(near(s.input_to_display_p50_ms, 40.0));
    // Publish-to-display for frame 1 (12 ms) and frame 2 (9 ms).
    CHECK(near(s.publish_to_display_p50_ms, 9.0) || near(s.publish_to_display_p50_ms, 12.0));
    const std::filesystem::path csv_path = std::filesystem::path(alamo::test::artifact_dir()) / "land_skirmish_latency_1934.csv";
    CHECK(land_tracker.write_csv(csv_path.string()));
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_present_latency_tests") {
    test_full_correlation_percentiles_and_phase();
    test_refusal_accounting();
    test_fallback_without_present_wait2();
    test_swapchain_pause_and_retired_waits();
    test_bounded_queue_drops_oldest();
    test_write_csv_exact_header_and_rows();
    test_display_intervals();
    test_motion_clock_draws_even_steps();
    test_stop_and_join_wakes_blocked_watcher();
    test_land_skirmish_latency_and_immediate_feedback_1934();
    return alamo::test::report("alamo_game_present_latency_tests");
}
