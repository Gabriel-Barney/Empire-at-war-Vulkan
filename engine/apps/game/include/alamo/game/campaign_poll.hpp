// #1937 (Simulation 19a.1): Bounded, generation-tagged campaign poll signal channel.
//
// Decouples campaign galactic pacing on the dedicated simulation owner thread from direct
// main-thread frame-loop ticking while preserving exact CampaignPollSchedule / sim::present_delay_ms
// pacing semantics (at most one tick per eligible Begin, intervening unpolled renders leave the
// armed deadline intact, uint32 clock wraps reset cleanly, and bounded capacity drops excess without
// catch-up bursts). Zero Vulkan, App, or game_display dependencies.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

#include "alamo/sim/pacing.hpp"

namespace alamo::game {

struct CampaignPollSignal {
    enum class Kind : uint8_t {
        Begin = 0,
        AfterPresent = 1,
        Reset = 2,
    };

    Kind kind = Kind::Begin;
    uint64_t session_generation = 0;
    uint32_t mode_instance = 0;
    uint64_t frame_id = 0;
    uint32_t now_ms = 0;
};

struct CampaignPollStats {
    uint64_t polls_enqueued = 0;
    uint64_t after_present_enqueued = 0;
    uint64_t polls_executed = 0;
    uint64_t polls_skipped_delay = 0;
    uint64_t polls_superseded = 0;  // #2064: a Begin with a later Begin queued behind it (a backlog after an owner stall)
    uint64_t after_present_armed = 0;
    uint64_t after_present_ignored_unpolled = 0;
    uint64_t rejected_stale_gen = 0;
    uint64_t rejected_stale_mode = 0;
    uint64_t dropped_overflow = 0;
    uint64_t resets = 0;
    uint64_t timer_wraps = 0;
    uint64_t high_water = 0;
};

struct PollDecision {
    bool should_tick = false;
    uint32_t tick_now_ms = 0;
    uint64_t frame_id = 0;
};

struct CampaignPollTraceEntry {
    uint64_t frame_id = 0;
    uint32_t begin_ms = 0;
    uint32_t after_present_ms = 0;
    bool polled = false;
    uint32_t armed_delay_ms = 0;
    bool ticked = false;
};

class CampaignPollChannel {
public:
    static constexpr size_t kDefaultCapacity = 64;  // limit: guard bounded campaign poll signal queue without catch-up backlog

    explicit CampaignPollChannel(size_t capacity = kDefaultCapacity, uint32_t fps_cap = sim::kDefaultFpsCap,
                                 bool fast_clock = false);

    CampaignPollChannel(const CampaignPollChannel&) = delete;
    CampaignPollChannel& operator=(const CampaignPollChannel&) = delete;

    // Optional wake callback, invoked outside mu_ whenever a signal is accepted. Replacing or clearing it waits for a call
    // in flight (#2077), so whatever the old callback calls into may be destroyed once this returns. The callback must not
    // call this.
    void set_wake_callback(std::function<void()> on_signal);

    // Owner updates the active (session_generation, mode_instance) epoch.
    // Resets the internal poll schedule and purges any stale queued signals.
    void set_active_epoch(uint64_t session_generation, uint32_t mode_instance);

    // Resets the internal poll schedule (previous_ms_, delay_ms_, polled_) without changing epoch.
    void reset_schedule();

    // Non-blocking producer calls (main thread -> owner thread).
    // Returns false if rejected for a stale session_generation or mode_instance.
    // On queue overflow, drops the oldest non-critical signal to stay bounded without catch-up bursts.
    bool post_begin(uint64_t session_generation, uint32_t mode_instance, uint64_t frame_id, uint32_t now_ms);
    bool post_after_present(uint64_t session_generation, uint32_t mode_instance, uint64_t frame_id, uint32_t now_ms);
    bool post_reset(uint64_t session_generation, uint32_t mode_instance, uint64_t frame_id = 0, uint32_t now_ms = 0);

    // Owner consumer call: processes pending signals in FIFO order until either an eligible Begin is found
    // (returning PollDecision{true, now_ms, frame_id} for AT MOST ONE tick) or the queue is drained. #2064: a Begin with
    // a later Begin queued behind it is superseded, not polled (inline polls once a frame with the current time, so an
    // owner stall's backlog of frames yields one tick, not a catch-up burst).
    PollDecision drain_next_decision();

    // Optional trace update when the owner records whether session->loop_iteration actually stepped a tick.
    void record_tick_outcome(uint64_t frame_id, bool ticked);

    // Lock-free pending check for wait predicates (safe to call while holding another lock).
    bool has_pending() const noexcept { return pending_count_.load(std::memory_order_acquire) > 0; }
    size_t pending_count() const noexcept { return pending_count_.load(std::memory_order_acquire); }
    size_t capacity() const noexcept { return capacity_; }
    uint32_t fps_cap() const noexcept { return fps_cap_; }
    bool has_pending_reset() const noexcept { return pending_resets_.load(std::memory_order_acquire) > 0; }

    uint64_t active_generation() const;
    uint32_t active_mode_instance() const;
    CampaignPollStats stats() const;

    // Optional per-frame trace for parity verification against inline CampaignPollSchedule.
    void enable_trace(bool enabled);
    std::vector<CampaignPollTraceEntry> trace() const;
    void clear_trace();

    // Clears queue, epoch, schedule, stats and trace.
    void reset_all();

private:
    bool enqueue_signal(CampaignPollSignal sig);
    bool check_epoch_locked(uint64_t session_generation, uint32_t mode_instance);
    void reset_schedule_locked(bool count_reset);
    void evict_one_locked();
    void update_trace_after_present_locked(uint64_t frame_id, uint32_t now_ms, uint32_t armed_delay_ms);

    const size_t capacity_;
    const uint32_t fps_cap_;
    const bool fast_clock_;

    mutable std::mutex mu_;
    std::atomic<size_t> pending_count_{0};
    std::atomic<size_t> pending_resets_{0};
    std::deque<CampaignPollSignal> queue_;
    std::mutex wake_mu_;               // held for the length of a wake call; never taken under mu_
    std::function<void()> on_signal_;  // guarded by wake_mu_

    bool has_active_epoch_ = false;
    uint64_t active_gen_ = 0;
    uint32_t active_mode_ = 0;

    uint32_t previous_ms_ = 0;
    uint32_t delay_ms_ = 0;
    bool polled_ = false;
    uint64_t polled_frame_id_ = 0;

    CampaignPollStats stats_{};
    bool trace_enabled_ = false;
    std::vector<CampaignPollTraceEntry> trace_;
};

}  // namespace alamo::game
