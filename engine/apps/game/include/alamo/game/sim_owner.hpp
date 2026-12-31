// #1909 (10s) / #1910 (11a): Dedicated simulation owner thread with bounded, synchronized publication exchange.
//
// Ownership rules:
//   * One GameSession is constructed, started/restored, ticked, captured and destroyed exclusively on the owner
//     thread. No Lua VM or live simulation state ever crosses back to the caller.
//   * Out-of-band cancellation (request_stop) wakes pacing, tick-hold, start-pause and full-queue publication waits
//     independently of queue capacity before joining the owner thread.
//   * The last complete immutable publication remains valid after capture failure, cancellation and teardown.
//   * Shared tick profiling is isolated per workload (#1918 / 08) and kept off by default on SimOwner runs;
//     independent per-thread monotonic timestamps correlate owner ticks with frame IDs on the caller.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "alamo/core/host_handle.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/game/game_session.hpp"

namespace alamo::game {

class CampaignPollChannel;
class MediaGateFence;

struct SimOwnerTiming {
    uint64_t sequence = 0;      // 0 = initial capture, 1..N = tick captures
    uint64_t tick = 0;          // owner ticks completed (0 = initial)
    uint64_t sim_frame = 0;     // session.host().frame()
    int64_t scheduled_ns = 0;   // monotonic ns when this tick was due
    int64_t start_ns = 0;       // monotonic ns when tick execution began
    int64_t logic_end_ns = 0;   // monotonic ns after GameSession::tick / loop_iteration
    int64_t capture_end_ns = 0; // monotonic ns after capture_fn completed
    int64_t publish_end_ns = 0; // monotonic ns after bounded publication succeeded
    double logic_ms = 0.0;
    double capture_ms = 0.0;
    double publish_ms = 0.0;
    double total_ms = 0.0;      // start_ns -> publish_end_ns
    double lateness_ms = 0.0;   // max(0, start_ns - scheduled_ns)
    size_t copy_bytes = 0;
    size_t queue_depth = 0;
    bool held = false;
};

struct SimOwnerPublication {
    std::shared_ptr<const void> payload;
    SimOwnerTiming timing;
    bool discontinuity = false;
    bool in_battle = false;
    uint64_t mode_instance = 0;
};

// #2071: a publication dropped from a full queue (block_when_full off) hands its discontinuity to the one that
// replaced it, so the consumer still resets its view across a mode change it never saw.
inline void carry_dropped_publication(SimOwnerPublication& next, const SimOwnerPublication& dropped) {
    next.discontinuity = next.discontinuity || dropped.discontinuity;
}

struct SimOwnerHooks {
    // Runs on the owner thread right after GameSession startup/restore succeeds (before initial capture).
    std::function<bool(GameSession& session, std::string& err)> on_session_ready;
    // Runs on the owner thread before pacing/ticking the next 1-based tick (e.g. deterministic barrier).
    std::function<void(uint64_t next_tick, const std::function<bool()>& stop_requested)> on_before_tick;
    // Runs on the owner thread just before entering a pacing wait.
    std::function<void(uint64_t next_tick)> on_pacing_wait;
    // Runs on the owner thread immediately after a tick succeeds (before on_after_tick / capture) with mutable
    // owner-thread access for mode transitions, battle-entry [AutoSave], LOAD_CAMPAIGN, and campaign-end snapshots.
    std::function<bool(GameSession& session, uint64_t tick, bool was_in_battle, uint64_t prev_mode, std::string& err)>
        on_owner_post_tick;
    // Runs on the owner thread immediately after a tick succeeds (before capture).
    std::function<bool(const GameSession& session, uint64_t tick, std::string& err)> on_after_tick;
    // Runs on the owner thread using sim_js to produce an immutable capture payload.
    std::function<bool(const GameSession& session, jobs::JobSystem& sim_js, uint64_t seq,
                       std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string& out_err)>
        capture_fn;
    // Runs on the owner thread when block_when_full is true and the bounded queue is full.
    std::function<void(uint64_t tick)> on_publish_blocked;
};

struct SimOwnerConfig {
    const GameData* data = nullptr;
    jobs::JobSystem* sim_js = nullptr;
    SessionSpec spec;
    std::string save_path;               // non-empty => restore via load_game(); empty => new GameSession(spec)
    bool allow_different_data = false;
    StoryTextLookup story_text;          // #1908 immutable text source kept alive through VM shutdown
    const commands::CommandRecording* replay = nullptr;
    commands::CommandRecording* record = nullptr;
    uint32_t crc_cadence = 0;            // 0 = keep session default
    uint64_t max_ticks = 0;              // 0 = run until request_stop()
    bool realtime_pacing = false;        // true = 30 Hz wall-clock pacing; false = immediate ticks
    bool fast_clock = false;             // true = synthetic clock pacing without wall-clock sleeps (bounded by queue_capacity)
    bool start_paused = false;           // true = pause after initial capture until begin_run()
    bool skip_initial_capture = false;   // true = defer seq 0 capture until trigger_initial_capture()
    size_t queue_capacity = 2;           // bounded publication queue (>= 1)
    bool block_when_full = false;        // true = producer blocks until space or stop; false = drop oldest queued
    uint64_t hold_tick = 0;              // > 0: hold before this 1-based tick for hold_ms
    uint32_t hold_ms = 0;
    MediaGateFence* media_gate = nullptr;  // #1927 (13b): optional tick-gating media fence
    CampaignPollChannel* campaign_poll = nullptr;  // #1937 (19a.1): optional campaign poll-driven pacing channel
    uint64_t session_generation = 1;
    uint64_t mode_instance = 1;            // 0 => follow session->active_mode_instance() dynamically (always dynamic when campaign_poll != nullptr)
    bool allow_isolated_profile = false; // #1924: allow isolated per-workload profiling (#1918) while running
    size_t keep_tick_timings = 0;        // > 0: tick_timings() keeps about the newest N (live play); 0 = every tick (benchmarks)
};

class SimOwner {
public:
    SimOwner() = default;
    ~SimOwner();

    SimOwner(const SimOwner&) = delete;
    SimOwner& operator=(const SimOwner&) = delete;

    // Disables shared tick profiling, spawns the owner thread, starts/restores GameSession and publishes seq 0.
    // Returns false (with *err populated and owner thread already joined) on startup/restore/initial-capture failure.
    bool start(SimOwnerConfig cfg, SimOwnerHooks hooks = {}, std::string* err = nullptr);

    // Runs a single seq-0 capture on the owner thread while parked at start_paused (used when tables are built on main).
    bool trigger_initial_capture(std::string* err = nullptr);

    // Releases the start_paused gate and sets the monotonic wall-clock origin (0 => profile::now_ns()).
    void begin_run(int64_t t0_ns = 0);

    // Dynamically holds or releases ticking on the owner thread (always woken by request_stop()).
    void set_tick_hold(bool held);
    // #2063: the App's sim gate hold (pause menu, its dialogs, pause movies, ...), a hold of its own beside
    // set_tick_hold's battle enter / end hold: ticking waits while either is set.
    void set_gate_hold(bool held);

    // Out-of-band wake for pacing / campaign-poll waits (safe to call from any thread).
    void wake();

    // Queues a callback to run on the owner thread at the next safe point outside SimOwner::mu_.
    // Returns false (without invoking on_cancel) if op is empty or the owner is stopped/stopping.
    // Every accepted op has either op(session) or on_cancel() invoked exactly once (outside mu_).
    bool enqueue_session_op(std::function<void(GameSession&)> op, std::function<void()> on_cancel = {});

    // Parks the owner thread at a completed tick boundary (after AI-lane quiesce) before starting any next tick.
    // Returns true iff the owner reached the parked state before timeout_ms or stop.
    bool park(uint32_t timeout_ms = 5000);

    // Resumes a parked owner thread.
    void resume_parked();

    bool is_parked() const;

    // True when load_game() refused purely for different game data, or succeeded with allow_different_data=true.
    bool loaded_different_data() const;

    // Out-of-band cancellation: wakes pacing, start-pause, tick-hold, park and full-queue waits immediately.
    void request_stop();

    // Cancels if not already finished and joins the owner thread. Safe to call repeatedly.
    void join();

    // Non-blocking consumer accessors (safe during ticks, holds, failure and after teardown).
    std::shared_ptr<const SimOwnerPublication> pop_publication();
    std::shared_ptr<const SimOwnerPublication> latest_publication() const;
    std::shared_ptr<const SimOwnerPublication> wait_publication(uint64_t min_seq, uint32_t timeout_ms);
    size_t queued_count() const;

    bool running() const;
    bool completed() const;
    bool failed() const;
    bool stop_requested() const { return stop_requested_.load(std::memory_order_acquire); }
    bool is_holding_tick() const { return holding_tick_.load(std::memory_order_acquire); }
    std::string error() const;
    std::thread::id owner_thread_id() const;
    uint64_t ticks_completed() const;
    // #2063: realtime-paced loop passes that ran no tick (a paused battle waits on its wake instead of polling).
    uint64_t idle_passes() const { return idle_passes_.load(std::memory_order_relaxed); }
    uint64_t final_frame() const;
    std::vector<SimOwnerTiming> tick_timings() const;

    // Valid after join().
    const CrcLog& crc_log() const { return crc_log_; }
    // Valid after start() when save_path was used.
    const SaveFile& loaded_save() const { return loaded_save_; }

private:
    struct OwnerOp {
        std::function<void(GameSession&)> op;
        std::function<void()> on_cancel;
    };

    void thread_main();
    bool publish_locked_or_wait(std::shared_ptr<SimOwnerPublication> pub, bool is_initial);
    void signal_wake_locked();
    void drain_pending_ops(GameSession& session);
    void cancel_pending_ops();
    bool service_park_if_requested(GameSession& session, bool& have_rt_tick);

    SimOwnerConfig cfg_;
    SimOwnerHooks hooks_;
    std::thread thread_;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> holding_tick_{false};
    std::atomic<uint64_t> idle_passes_{0};
    unique_handle stop_event_;  // Win32 manual-reset event for out-of-band wake of high-res pacing waits
    unique_handle wake_event_;  // Win32 auto-reset event for owner ops / park wakes during pacing waits

    bool startup_done_ = false;
    bool startup_ok_ = false;
    bool run_released_ = false;
    bool initial_capture_requested_ = false;
    bool initial_capture_done_ = false;
    bool initial_capture_ok_ = true;
    std::string initial_capture_err_;
    bool tick_hold_flag_ = false;
    bool gate_hold_flag_ = false;  // #2063 set_gate_hold
    bool held_locked() const { return tick_hold_flag_ || gate_hold_flag_; }
    bool park_requested_ = false;
    bool parked_ = false;
    bool loaded_different_data_ = false;
    bool running_ = false;
    bool completed_ = false;
    bool failed_ = false;
    int64_t t0_ns_ = 0;

    std::thread::id owner_tid_{};
    std::string error_;
    uint64_t ticks_completed_ = 0;
    uint64_t final_frame_ = 0;
    std::deque<OwnerOp> pending_ops_;
    std::deque<std::shared_ptr<const SimOwnerPublication>> queue_;
    std::shared_ptr<const SimOwnerPublication> latest_;
    std::vector<SimOwnerTiming> timings_;

    CrcLog crc_log_;
    SaveFile loaded_save_;
};

// Parks a running owner (null or stopped: nothing to park) while another session loads on its job system; it resumes when
// this goes, unless release() handed it to whoever ends it.
class SimOwnerPark {
public:
    explicit SimOwnerPark(SimOwner* owner, uint32_t timeout_ms = 5000)
        : owner_(owner && owner->running() ? owner : nullptr), ok_(!owner_ || owner_->park(timeout_ms)) {}
    ~SimOwnerPark() {
        if (owner_) owner_->resume_parked();
    }
    SimOwnerPark(const SimOwnerPark&) = delete;
    SimOwnerPark& operator=(const SimOwnerPark&) = delete;
    bool ok() const { return ok_; }  // false: the owner did not park in time
    void release() { owner_ = nullptr; }

private:
    SimOwner* owner_;
    bool ok_;
};

}  // namespace alamo::game