// #1933 (Simulation 16): Standalone, Vulkan-free display-completion latency tracker.
// Correlates user input requests, published sim ticks, frame submissions, and VK_KHR_present_wait2
// display completion timestamps via an injectable WaitPresentFn callback.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace alamo::game {

// Blocks up to timeout_ns waiting for (swapchain_gen, present_id) to actually appear on screen.
// Returns true when displayed, false on timeout/retry, setting out_retired = true if the swapchain
// generation changed or waiting failed permanently.
using WaitPresentFn =
    std::function<bool(uint64_t swapchain_gen, uint64_t present_id, uint64_t timeout_ns, bool& out_retired)>;

// Injectable monotonic clock returning nanoseconds (defaults to std::chrono::steady_clock).
using PresentClockNsFn = std::function<int64_t()>;

// #2009 What a presented frame showed, for the evenness of frames and motion on screen.
struct PresentedMotion {
    bool steady = false;     // running play or a measured benchmark frame: no load, no streaming after one, no pause
    double tick = -1.0;      // the interpolated sim tick drawn; < 0 = none
    double period_ms = 0.0;  // the nominal time between ticks at the current game speed
};

struct PresentLatencySample {
    uint64_t frame = 0;
    uint64_t swapchain_gen = 0;
    uint64_t present_id = 0;
    uint64_t sim_tick = 0;
    int64_t pub_completed_ns = 0;
    int64_t submit_ns = 0;
    int64_t present_call_ns = 0;
    int64_t display_complete_ns = 0;
    double publish_to_display_ms = 0.0;
    double present_to_display_ms = 0.0;
    uint64_t request_id = 0;
    int64_t enqueue_ns = 0;
    double input_to_display_ms = 0.0;
    double sim_display_phase_ms = 0.0;  // phase offset modulo 33.3333 ms (30 Hz x 60 Hz sweep)
    bool used_present_wait2 = false;
    PresentedMotion motion;
};

// #2009 The spacing of steady frames on screen: the time from one frame's display completion to the next one's. A pair
// counts when both frames are steady, on the same swapchain and presented one after the other, both with a display time.
struct DisplayIntervals {
    size_t count = 0;
    double mean_ms = 0.0, stddev_ms = 0.0, p99_ms = 0.0, max_ms = 0.0;
    // Per pair, the refreshes it spans (rounded; needs refresh_hz): each one past the first showed the older frame again,
    // and a pair that spans none replaced the older frame before it was seen.
    size_t repeated_refreshes = 0, replaced_frames = 0;
    // How far each step of the drawn sim time (at one game speed) was from the time the step took on screen: 0 = motion in
    // step with the display. Ticks that run a little slower than their nominal period add a small constant.
    size_t motion_count = 0;
    double motion_stddev_ms = 0.0, motion_p99_ms = 0.0, motion_max_ms = 0.0;  // p99 / max of the absolute error
};
// `samples` in presentation order (PresentLatencyTracker::samples()); refresh_hz 0 = unknown.
DisplayIntervals display_intervals(const std::vector<PresentLatencySample>& samples, uint32_t refresh_hz);

struct PresentLatencySummary {
    size_t total_frames = 0;
    size_t completed_display_samples = 0;
    size_t missing_display_samples = 0;
    size_t request_samples = 0;
    size_t refusals = 0;
    size_t dropped_frames = 0;
    bool used_present_wait2 = false;
    double publish_to_display_p50_ms = 0.0;
    double publish_to_display_p95_ms = 0.0;
    double publish_to_display_p99_ms = 0.0;
    double input_to_display_p50_ms = 0.0;
    double input_to_display_p95_ms = 0.0;
    double input_to_display_p99_ms = 0.0;
    uint32_t refresh_hz = 0;
    DisplayIntervals intervals;
};

class PresentLatencyTracker {
public:
    static constexpr size_t kMaxPending = 512;
    static constexpr size_t kMaxTickHistory = 1024;
    static constexpr size_t kMaxPendingRequests = 1024;
    static constexpr uint64_t kWaitTimeoutNs = 10'000'000ull;  // 10 ms poll slice for prompt stop/pause
    static constexpr double kSimPeriodMs = 1000.0 / 30.0;     // 30 Hz sim period for phase sweep

    PresentLatencyTracker() = default;
    ~PresentLatencyTracker();

    PresentLatencyTracker(const PresentLatencyTracker&) = delete;
    PresentLatencyTracker& operator=(const PresentLatencyTracker&) = delete;
    PresentLatencyTracker(PresentLatencyTracker&&) = delete;
    PresentLatencyTracker& operator=(PresentLatencyTracker&&) = delete;

    // Optional clock override (primarily for deterministic unit tests). Call before start().
    void set_clock(PresentClockNsFn clock_fn);

    void set_refresh_hz(uint32_t hz);  // the display's rate, for DisplayIntervals

    void start(WaitPresentFn wait_fn);
    void stop_and_join();

    // Drains queued waits and blocks until any active wait_fn call returns, so the swapchain can be recreated safely.
    void pause_for_swapchain_change();

    void record_request_enqueued(uint64_t request_id, int64_t enqueue_ns, uint64_t input_frame);
    void record_request_scheduled(uint64_t request_id, uint64_t effect_tick);
    void record_request_refused(uint64_t request_id);
    void record_tick_published(uint64_t sim_tick, int64_t pub_completed_ns);
    void record_frame_presented(uint64_t frame_index, uint64_t swapchain_gen, uint64_t present_id,
                                uint64_t published_tick, int64_t submit_ns, int64_t present_call_ns,
                                bool used_present_wait2, const PresentedMotion& motion = {});

    PresentLatencySummary summary() const;
    std::vector<PresentLatencySample> samples() const;
    bool write_csv(const std::string& path) const;
    std::string format_summary() const;

private:
    struct PendingRequest {
        uint64_t request_id = 0;
        int64_t enqueue_ns = 0;
        uint64_t input_frame = 0;
        uint64_t effect_tick = 0;
        bool scheduled = false;
    };

    void watcher_loop();
    int64_t now_ns_unlocked() const;
    void retire_pending_unlocked();
    void complete_sample_unlocked(PresentLatencySample& sample, int64_t display_complete_ns);
    void record_missing_unlocked(PresentLatencySample& sample);
    void push_pending_unlocked(const PresentLatencySample& sample);
    void trim_requests_unlocked();

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::condition_variable idle_cv_;

    WaitPresentFn wait_fn_;
    PresentClockNsFn clock_fn_;
    std::thread watcher_;
    bool running_ = false;
    bool stop_requested_ = false;
    bool pause_requested_ = false;
    bool in_wait_ = false;
    uint64_t gen_epoch_ = 0;

    std::unordered_map<uint64_t, int64_t> tick_pub_ns_;
    std::deque<uint64_t> tick_order_;

    std::unordered_map<uint64_t, PendingRequest> requests_by_id_;
    std::deque<uint64_t> request_order_;
    std::vector<uint64_t> scheduled_ids_;

    std::deque<PresentLatencySample> pending_;
    std::vector<PresentLatencySample> samples_;

    size_t total_frames_ = 0;
    size_t completed_display_samples_ = 0;
    size_t missing_display_samples_ = 0;
    size_t request_samples_ = 0;
    size_t refusals_ = 0;
    size_t dropped_frames_ = 0;
    uint32_t refresh_hz_ = 0;
};

inline int64_t present_latency_now_ns() {
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count());
}

inline PresentLatencyTracker* present_latency_ptr(const std::shared_ptr<void>& p) {
    return static_cast<PresentLatencyTracker*>(p.get());
}

}  // namespace alamo::game
