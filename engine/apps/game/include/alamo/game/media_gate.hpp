// #1927 (Simulation 13b): Tick-gating media fence and reserved gameplay feedback delivery.
//
// Models the three media operations that gate the next simulation tick on the owner thread:
//   * PausingMovie       (Pause_Game_While_Playing movie; requires STORY_MOVIE_DONE feedback before ack)
//   * CinematicRateLock  (Lua cinematic rate lock activation/release; ack confirms rate lock applied)
//   * BlockingSpeech     (speech that gates the next tick; requires STORY_SPEECH_DONE feedback before ack)
//
// Presentation-only media (non-pausing advisor heads, SFX, ambient cues) is never registered here and never stalls ticks.
// Every open gate reserves its own dedicated feedback slot inside MediaGateFence, completely independent of a saturated
// normal CommandAdmissionQueue inbox, so required media completion feedback and acks can never deadlock behind player
// orders. Out-of-band cancellation wakes waiting owners immediately regardless of main-thread stalls.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/game/sim_gate.hpp"

namespace alamo::game {

class GameSession;

using MediaGateOpId = uint64_t;
inline constexpr MediaGateOpId kNoMediaGateOpId = 0;

// 30 Hz cinematic rate lock period (FrameSynchronizer::set_cinematic_lock / GameSession::cinematic_rate_lock).
inline constexpr uint32_t kCinematicRateLockPeriodMs = 33;

enum class MediaGateKind : uint8_t {
    PausingMovie = 0,       // Pause_Game_While_Playing movie; requires STORY_MOVIE_DONE feedback before ack
    CinematicRateLock = 1,  // Lua cinematic rate lock activation/release gate; ack confirms rate lock state applied
    BlockingSpeech = 2,     // speech that gates the next tick; requires STORY_SPEECH_DONE feedback before ack
};

const char* media_gate_kind_name(MediaGateKind k) noexcept;

enum class MediaGateAckStatus : uint8_t {
    Acknowledged = 0,
    MissingRequiredFeedback = 1,
    StaleGeneration = 2,
    StaleMode = 3,
    UnknownOrDuplicate = 4,
    Cancelled = 5,
};

const char* media_gate_ack_status_name(MediaGateAckStatus s) noexcept;

enum class MediaGateWaitResult : uint8_t {
    Clear = 0,
    Cancelled = 1,
    TimedOut = 2,
    GenerationRetired = 3,
};

const char* media_gate_wait_result_name(MediaGateWaitResult r) noexcept;

struct MediaGateRequest {
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint64_t origin_tick = 0;
    MediaGateKind kind = MediaGateKind::PausingMovie;
    std::string name;
    bool requires_feedback = true;
    bool cinematic_rate_locked = false;

    static MediaGateRequest pausing_movie(uint64_t gen, uint64_t mode, uint64_t tick, std::string movie_name) {
        return {gen, mode, tick, MediaGateKind::PausingMovie, std::move(movie_name), true, false};
    }
    static MediaGateRequest blocking_speech(uint64_t gen, uint64_t mode, uint64_t tick, std::string speech_name) {
        return {gen, mode, tick, MediaGateKind::BlockingSpeech, std::move(speech_name), true, false};
    }
    static MediaGateRequest cinematic_rate_lock(uint64_t gen, uint64_t mode, uint64_t tick, bool locked,
                                                std::string label = {}) {
        return {gen, mode, tick, MediaGateKind::CinematicRateLock, std::move(label), false, locked};
    }
};

// Immutable snapshot of an active open gate for the host/main thread to service.
struct MediaGateEntry {
    MediaGateOpId op_id = kNoMediaGateOpId;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint64_t origin_tick = 0;
    MediaGateKind kind = MediaGateKind::PausingMovie;
    std::string name;
    bool requires_feedback = false;
    bool feedback_supplied = false;
    bool cinematic_rate_locked = false;
};

// Gameplay feedback carried on MediaGateFence's reserved channel (drained before advancing the next tick).
struct MediaGateFeedback {
    MediaGateOpId op_id = kNoMediaGateOpId;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint64_t origin_tick = 0;
    MediaGateKind kind = MediaGateKind::PausingMovie;
    std::string name;
    commands::EventData event;
};

struct MediaGateStats {
    uint64_t gates_opened = 0;
    uint64_t gates_acknowledged = 0;
    uint64_t feedback_reserved_delivered = 0;
    uint64_t rejected_missing_feedback = 0;
    uint64_t stale_ignored = 0;
    uint64_t duplicate_ignored = 0;
    uint64_t cancelled_waits = 0;
    uint64_t peak_active_gates = 0;
};

// Thread-safe tick-gating media fence with per-gate reserved feedback slots and out-of-band cancellation.
// Completely independent of CommandAdmissionQueue saturation.
class MediaGateFence {
public:
    MediaGateFence() = default;
    MediaGateFence(const MediaGateFence&) = delete;
    MediaGateFence& operator=(const MediaGateFence&) = delete;

    // Resets all active gates, reserved feedback, epoch tracking, cancellation flag and stats.
    void reset();

    // Opens a gating media operation and reserves its dedicated feedback slot.
    // Returns kNoMediaGateOpId if cancelled or if (session_generation, mode_instance) is older than the active epoch.
    MediaGateOpId open_gate(MediaGateRequest req);

    bool has_active_gate(uint64_t session_generation, uint64_t mode_instance) const;
    size_t active_gate_count() const;
    std::vector<MediaGateEntry> active_gates() const;
    size_t pending_reserved_feedback_count() const;
    bool cinematic_rate_locked() const;

    // Stores required gameplay feedback in the gate's dedicated reserved feedback slot (independent of normal inbox).
    // Returns false and increments stale_ignored / duplicate_ignored on stale epoch, unknown op_id, or duplicate supply.
    bool supply_feedback(MediaGateOpId op_id, uint64_t session_generation, uint64_t mode_instance,
                         commands::EventData feedback_event);

    // Acknowledges a pending gate operation.
    // Invariant: if requires_feedback is true and feedback has not been supplied yet, returns MissingRequiredFeedback
    // and keeps the gate open. Wakes waiters when the last active gate for (session_generation, mode_instance) closes.
    MediaGateAckStatus acknowledge(MediaGateOpId op_id, uint64_t session_generation, uint64_t mode_instance);

    // Atomically stores reserved feedback (if not already supplied) and acknowledges the gate under one lock.
    MediaGateAckStatus supply_feedback_and_ack(MediaGateOpId op_id, uint64_t session_generation, uint64_t mode_instance,
                                               commands::EventData feedback_event);

    // Drains all reserved gate feedback in strict op-id FIFO order for direct owner admission before the next tick.
    void drain_reserved_feedback(std::vector<MediaGateFeedback>& out);

    // Atomically drains reserved feedback, checks whether any active gate remains for (session_generation, mode_instance),
    // and reads cinematic_rate_locked under one lock.
    void poll_state(uint64_t session_generation, uint64_t mode_instance, std::vector<MediaGateFeedback>& out_drained,
                    bool& out_held, bool& out_cinematic_locked);

    // Retires gates and undrained feedback from prior (generation, mode_instance) epochs and wakes all waiters.
    void retire_mode(uint64_t new_generation, uint64_t new_mode_instance);

    // Out-of-band cancellation: wakes any owner blocked in wait_until_clear() immediately.
    void request_cancel();
    void clear_cancel();
    bool cancel_requested() const noexcept;

    // Waits until no active gate remains for (session_generation, mode_instance), cancellation is requested,
    // the generation/mode is retired, or timeout_ms expires.
    MediaGateWaitResult wait_until_clear(uint64_t session_generation, uint64_t mode_instance, uint32_t timeout_ms);

    MediaGateStats stats() const;

private:
    bool has_active_gate_locked(uint64_t session_generation, uint64_t mode_instance) const noexcept;
    bool is_epoch_older_locked(uint64_t session_generation, uint64_t mode_instance) const noexcept;
    void retire_prior_epoch_locked(uint64_t new_generation, uint64_t new_mode_instance);
    void insert_reserved_feedback_locked(MediaGateFeedback fb);
    void drain_reserved_feedback_locked(std::vector<MediaGateFeedback>& out);
    MediaGateAckStatus classify_missing_op_locked(uint64_t session_generation, uint64_t mode_instance);
    MediaGateAckStatus find_gate_locked(MediaGateOpId op_id, uint64_t session_generation, uint64_t mode_instance,
                                        std::vector<MediaGateEntry>::iterator& out_it);
    bool record_feedback_locked(MediaGateEntry& entry, commands::EventData feedback_event);
    bool finish_ack_locked(std::vector<MediaGateEntry>::iterator it, uint64_t session_generation,
                           uint64_t mode_instance);

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::atomic<bool> cancelled_{false};
    MediaGateOpId next_op_id_ = 1;
    bool has_active_epoch_ = false;
    uint64_t active_generation_ = 0;
    uint64_t active_mode_instance_ = 0;
    bool cinematic_rate_locked_ = false;
    std::vector<MediaGateEntry> active_gates_;
    std::vector<MediaGateFeedback> ready_feedback_;
    MediaGateStats stats_;
};

// Convenience builders for STORY_MOVIE_DONE and STORY_SPEECH_DONE port commands (story_ui_event).
commands::EventData make_movie_done_feedback(std::string_view movie_name);
commands::EventData make_speech_done_feedback(std::string_view speech_name, bool tactical = false);

// Admits one drained reserved feedback event directly into GameSession (bypassing normal CommandAdmissionQueue).
bool admit_reserved_media_feedback(GameSession& session, const MediaGateFeedback& feedback);

struct MediaGatePollResult {
    SimPollResult poll;
    uint32_t reserved_feedback_drained = 0;
    bool held_by_media_gate = false;
    bool cinematic_rate_locked = false;
};

// Controlled-clock SimGatePoller integration helper:
//   1. Drains and admits reserved gate feedback first (independent of saturated player-order queues).
//   2. Holds ticking (SimHold::Movie) while fence.has_active_gate(session_generation, mode_instance) is true,
//      while still servicing controls through SimGatePoller.
//   3. Advances the next tick only once all gating operations for (session_generation, mode_instance) are acknowledged.
//   4. Presentation-only media (never opened in fence) never holds ticking.
MediaGatePollResult poll_with_media_gate(
    SimGatePoller& poller, MediaGateFence& fence, uint64_t session_generation, uint64_t mode_instance,
    uint32_t now_ms, const SimGateInput& base_input,
    const std::function<void(const MediaGateFeedback&)>& admit_reserved_feedback,
    const std::function<SimGatePoller::ControlPollState()>& service_controls,
    const std::function<bool(uint64_t& tick_after)>& run_one_tick);

}  // namespace alamo::game
