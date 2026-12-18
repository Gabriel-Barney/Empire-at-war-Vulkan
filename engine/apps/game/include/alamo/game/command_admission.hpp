// #1915 (06): correlated command and control admission, bounded inbox with reserved reply capacity, stable object
// identity validation, and selection / rename reconciliation on actual scheduler acknowledgements.
//
// Three distinct lifecycle stages are tracked explicitly:
//   1. Queue acceptance (AckStage::Accepted): request entered the bounded inbox with a reserved reply slot.
//   2. Scheduling (AckStage::Scheduled): owner validated session generation, mode instance and stable object identity,
//      then admitted the command/control to CommandScheduler, returning the actual (sequence, effect_tick).
//   3. Gameplay outcome (GameplayOutcome::Pending / Applied / RejectedBySim): observed only after effect_tick drains.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/scheduler.hpp"
#include "alamo/game/sim_gate.hpp"
#include "alamo/objects/object_store.hpp"

namespace alamo::game {

class GameSession;

using RequestId = uint64_t;
inline constexpr RequestId kNoRequestId = 0;

// Stable target identity: catches destroyed targets whose ObjectStore slot was reused by a later creation.
struct StableObjectRef {
    objects::ObjectId id = objects::kNoObjectId;
    uint32_t slot = 0;
    uint32_t creation_gen = 0;               // ObjectHandle::generation() (0 = generation unchecked)
    objects::TypeIndex type = objects::kNone;  // kNone = type unchecked

    static StableObjectRef from_handle(objects::ObjectId oid, objects::ObjectHandle h,
                                       objects::TypeIndex t = objects::kNone) noexcept {
        return {oid, h.slot(), h.generation(), t};
    }
    static StableObjectRef from_store(const objects::ObjectStore& store, objects::ObjectId oid) noexcept {
        const objects::ObjectHandle h = store.find(oid);
        if (!store.exists(h)) return {oid, 0, 0, objects::kNone};
        return {oid, h.slot(), h.generation(), store.type(h)};
    }
    bool valid() const noexcept { return id != objects::kNoObjectId; }
};

enum class AdmissionRefusal : uint8_t {
    None = 0,
    InboxFull,           // bounded inbox or reply capacity saturated; request was not enqueued
    NoSession,           // session missing or not started
    ReplayActive,        // replay stream owns commands; live submits refused
    StaleGeneration,     // request session_generation != active generation
    StaleMode,           // request mode_instance != active mode_instance
    StaleTarget,         // target missing, inactive, or slot reused (generation / type mismatch)
    SchedulerRejected,   // CommandScheduler refused (see AdmissionAck::reject_reason)
    UnsupportedControl,  // control not supported in current state (e.g. single-step while unpaused)
};

const char* admission_refusal_name(AdmissionRefusal r) noexcept;

// Ordered control operations routed through the same FIFO path as gameplay commands.
enum class ControlOpKind : uint8_t {
    None = 0,
    Pause,             // pause the session (submits Pause command)
    Resume,            // clears pause/resume hold BEFORE Resume command drains
    SingleStep,        // advance one tick while paused (where supported)
    SetFastForward,    // game speed toggle
    SetFleetCohesion,  // space fleet cohesion toggle (submits port command)
    SetGateHold,       // updates active gate hold reason (menu / cinematic / script / etc.)
};

struct ControlRequest {
    ControlOpKind kind = ControlOpKind::None;
    bool flag = false;
    SimHold gate_hold = SimHold::None;
};

struct AdmissionRequest {
    RequestId id = kNoRequestId;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    bool is_control = false;
    ControlRequest control;
    commands::EventData event;
    std::optional<StableObjectRef> target_ref;
    std::vector<uint32_t> predicted_selection;
    uint32_t rename_object = 0;
    std::string rename_name;
};

enum class AckStage : uint8_t {
    Accepted = 0,   // enqueued into bounded inbox with reserved reply capacity (not yet scheduled)
    Scheduled = 1,  // admitted to CommandScheduler with actual (sequence, effect_tick)
    Refused = 2,    // refused at enqueue or at owner admission
};

enum class GameplayOutcome : uint8_t {
    Pending = 0,       // effect_tick has not drained yet
    Applied = 1,       // drained and accepted by simulation rules on effect_tick
    RejectedBySim = 2, // drained on effect_tick and rejected by simulation rules
};

struct AdmissionAck {
    RequestId id = kNoRequestId;
    AckStage stage = AckStage::Refused;
    AdmissionRefusal refusal = AdmissionRefusal::None;
    commands::RejectReason reject_reason = commands::RejectReason::None;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint32_t sequence = 0;
    uint64_t effect_tick = 0;
    bool is_control = false;
    ControlOpKind control_kind = ControlOpKind::None;
    bool is_select = false;
    bool resume_hold_cleared = false;
    uint32_t rename_object = 0;
    std::string rename_name;
    GameplayOutcome gameplay_outcome = GameplayOutcome::Pending;

    bool accepted() const noexcept { return stage == AckStage::Accepted; }
    bool scheduled() const noexcept { return stage == AckStage::Scheduled; }
    bool refused() const noexcept { return stage == AckStage::Refused; }
};

struct AdmissionStats {
    uint64_t accepted = 0;
    uint64_t scheduled = 0;
    uint64_t refused_full = 0;
    uint64_t refused_stale_gen = 0;
    uint64_t refused_stale_mode = 0;
    uint64_t refused_stale_target = 0;
    uint64_t refused_scheduler = 0;
    uint64_t refused_other = 0;
    uint64_t replies_dropped = 0;  // invariant: always 0 because reply capacity is reserved on acceptance
};

// Summary of one owner-side admission drain (also drives SimGatePoller::ControlPollState).
struct AdmissionDrainSummary {
    uint32_t total_drained = 0;
    uint32_t controls_serviced = 0;
    uint32_t commands_scheduled = 0;
    uint32_t refused = 0;
    bool paused = false;
    bool resume_hold_cleared = false;
    bool single_step_requested = false;
    std::optional<SimHold> gate_hold_update;
};

// Validates `ref` against `store`: object must exist, be active, match slot+generation (if non-zero), and match type (if set).
bool validate_stable_target(const objects::ObjectStore& store, const StableObjectRef& ref) noexcept;

// Thread-safe bounded FIFO admission queue with reserved reply capacity.
// Invariant: replies_.size() + reserved_replies_ <= reply_capacity_ at all times, so an accepted request NEVER drops its reply.
class CommandAdmissionQueue {
public:
    explicit CommandAdmissionQueue(size_t inbox_capacity = 64, size_t reply_capacity = 128);

    void reset();
    void set_capacities(size_t inbox_capacity, size_t reply_capacity);
    size_t inbox_capacity() const;
    size_t reply_capacity() const;
    size_t inbox_size() const;
    size_t reply_size() const;
    size_t reserved_replies() const;

    // Enqueues one command or control request. Returns Accepted (with assigned RequestId and reserved reply slot) or
    // Refused(InboxFull) immediately if either inbox or reply capacity is saturated.
    AdmissionAck enqueue(AdmissionRequest req);

    // Helper factories for common requests.
    AdmissionAck enqueue_command(uint64_t session_gen, uint64_t mode_instance, commands::EventData ev,
                                 std::optional<StableObjectRef> target_ref = std::nullopt,
                                 std::vector<uint32_t> predicted_selection = {},
                                 uint32_t rename_object = 0, std::string rename_name = {});
    AdmissionAck enqueue_control(uint64_t session_gen, uint64_t mode_instance, ControlRequest ctrl);

    // Drains all currently queued requests in strict FIFO arrival order on the simulation owner.
    // Validates session_generation, mode_instance and stable target identity before admitting to GameSession.
    // Always safe to call while paused so controls (Resume, SingleStep, FastForward, GateHold) are serviced during pause.
    AdmissionDrainSummary drain_on_owner(GameSession& session, uint64_t active_generation, uint64_t active_mode_instance);

    // Consumes all ready replies in FIFO order, freeing reply capacity.
    void take_replies(std::vector<AdmissionAck>& out);

    // Marks gameplay outcomes for previously scheduled requests once `drained_tick` has run (distinct from scheduling).
    static GameplayOutcome classify_gameplay_outcome(uint64_t effect_tick, uint64_t drained_tick, bool sim_rejected) noexcept;

    AdmissionStats stats() const;

private:
    mutable std::mutex mu_;
    size_t inbox_capacity_ = 64;
    size_t reply_capacity_ = 128;
    RequestId next_id_ = 1;
    std::deque<AdmissionRequest> inbox_;
    std::deque<AdmissionAck> replies_;
    size_t reserved_replies_ = 0;
    uint64_t reset_epoch_ = 0;
    AdmissionStats stats_;
};

// Reconciles predicted local selection against real scheduler acknowledgements without replaying unit audio
// or letting an older selection's ack/refusal overwrite a newer local selection.
class SelectionReconciler {
public:
    void reset();
    // Called on the input frame when a local Select command is issued.
    void on_local_select(RequestId req_id, std::vector<uint32_t> predicted);
    // Called when a scheduler ack or refusal arrives for any request. Returns true if local selection changed.
    bool on_ack(const AdmissionAck& ack, std::span<const uint32_t> authoritative_selection);
    // Called when a tick snapshot/frame publishes authoritative selection. Returns true if local selection changed.
    bool on_published_tick(uint64_t published_tick, std::span<const uint32_t> authoritative_selection);
    // Replaces local selection directly (e.g. non-command UI sync when no request is pending).
    void set_synced(std::vector<uint32_t> synced);

    const std::vector<uint32_t>& selection() const noexcept { return local_selection_; }
    bool awaiting_ack() const noexcept { return awaiting_ack_; }
    bool awaiting_effect_tick() const noexcept { return awaiting_effect_tick_; }
    bool pending() const noexcept { return awaiting_ack_ || awaiting_effect_tick_; }
    RequestId latest_request() const noexcept { return latest_req_; }
    uint64_t effect_tick() const noexcept { return effect_tick_; }

private:
    std::vector<uint32_t> local_selection_;
    RequestId latest_req_ = kNoRequestId;
    uint64_t effect_tick_ = 0;
    bool awaiting_ack_ = false;
    bool awaiting_effect_tick_ = false;
};

// Host-side state held inside SessionPresentation (zero extra members on App; movable for end_session()).
struct AdmissionHost {
    std::unique_ptr<CommandAdmissionQueue> queue_ptr = std::make_unique<CommandAdmissionQueue>();
    SelectionReconciler selection;
    uint64_t session_generation = 0;
    SimHold active_gate_hold = SimHold::None;
    bool single_step_pending = false;

    CommandAdmissionQueue& queue() {
        if (!queue_ptr) queue_ptr = std::make_unique<CommandAdmissionQueue>();
        return *queue_ptr;
    }
    void begin_session() {
        ++session_generation;
        queue().reset();
        selection.reset();
        active_gate_hold = SimHold::None;
        single_step_pending = false;
    }
    void end_session() {
        queue().reset();
        selection.reset();
        active_gate_hold = SimHold::None;
        single_step_pending = false;
    }
};

}  // namespace alamo::game
