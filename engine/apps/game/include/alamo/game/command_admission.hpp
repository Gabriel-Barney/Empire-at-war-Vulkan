// #1915 (06) / #1922 (10): correlated command and control admission, bounded inbox and payload byte budgets with
// reserved reply capacity, gameplay feedback non-overtaking barrier, out-of-band cancellation independent of full
// queues, stable object identity validation, and selection / rename reconciliation on actual scheduler acks.
//
// Three distinct lifecycle stages are tracked explicitly:
//   1. Queue acceptance (AckStage::Accepted): request entered the bounded inbox with reserved reply slot & bytes.
//   2. Scheduling (AckStage::Scheduled): owner validated session generation, mode instance and stable object identity,
//      then admitted the command/control to CommandScheduler, returning the actual (sequence, effect_tick).
//   3. Gameplay outcome (GameplayOutcome::Pending / Applied / RejectedBySim): observed only after effect_tick drains.
#pragma once
#include <array>
#include <atomic>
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

// Stable target identity: catches destroyed targets whose ObjectStore slot was reused by a later creation
// and (#1936) galactic planets/fleets/objects whose owner changed before admission.
struct StableObjectRef {
    static constexpr int32_t kOwnerUnchecked = -2;

    objects::ObjectId id = objects::kNoObjectId;
    uint32_t slot = 0;
    uint32_t creation_gen = 0;                 // ObjectHandle::generation() (0 = generation unchecked)
    objects::TypeIndex type = objects::kNone;  // kNone = type unchecked
    int32_t expected_owner = kOwnerUnchecked;  // -2 = unchecked, -1 = unowned, >= 0 = owner must match

    static StableObjectRef from_handle(objects::ObjectId oid, objects::ObjectHandle h,
                                       objects::TypeIndex t = objects::kNone,
                                       int32_t owner = kOwnerUnchecked) noexcept {
        return {oid, h.slot(), h.generation(), t, owner};
    }
    static StableObjectRef from_store(const objects::ObjectStore& store, objects::ObjectId oid,
                                      bool check_owner = false) noexcept {
        const objects::ObjectHandle h = store.find(oid);
        if (!store.exists(h)) return {oid, 0, 0, objects::kNone, kOwnerUnchecked};
        return {oid, h.slot(), h.generation(), store.type(h), check_owner ? store.owner(h) : kOwnerUnchecked};
    }
    bool valid() const noexcept { return id != objects::kNoObjectId; }
};

enum class AdmissionRefusal : uint8_t {
    None = 0,
    InboxFull,           // bounded inbox or reply slot capacity saturated; request was not enqueued
    PayloadBudgetFull,   // bounded inbox or reply payload byte budget saturated; request was not enqueued
    FeedbackPending,     // published gameplay feedback must be acknowledged before newer player orders
    Cancelled,           // out-of-band cancellation requested; queue closed to new requests
    NoSession,           // session missing or not started
    ReplayActive,        // replay stream owns commands; live submits refused
    StaleGeneration,     // request session_generation != active generation
    StaleMode,           // request mode_instance != active mode_instance
    StaleTarget,         // target missing, inactive, or slot reused (generation / type mismatch)
    OwnerChanged,        // #1936: galactic planet/fleet/object changed owner before admission
    SchedulerRejected,   // CommandScheduler refused (see AdmissionAck::reject_reason)
    UnsupportedControl,  // control not supported in current state (e.g. single-step while unpaused)
};

const char* admission_refusal_name(AdmissionRefusal r) noexcept;

// Ordered control operations routed through the same FIFO path as gameplay commands.
enum class ControlOpKind : uint8_t {
    None = 0,
    Pause,             // pause the session (submits Pause command)
    Resume,            // clears pause/resume hold BEFORE Resume command drains
    SingleStep,        // advance one tick while a pause stops them (GameSession::stopped)
    SetFastForward,    // game speed toggle
    SetFleetCohesion,  // space fleet cohesion toggle (submits port command)
    SetGateHold,       // updates active gate hold reason (menu / cinematic / script / etc.)
    // #2033 / #2034 / #2045: the dedicated owner's side of the host calls inline play makes on GameSession.
    CloseSpecialDialog,    // GameSession::close_special_dialog (a cancelled or refused special panel)
    PauseForStory,         // GameSession::pause_for_story (the PAUSE_GALACTIC story reward)
    SetGameSpeed,          // FrameSynchronizer speed index `value`: flag = galactic, else tactical
    SetAlwaysAutoResolve,  // ConflictManager config always_auto_resolve = flag (IDC_AUTORESOLVE)
    SetAiDifficulty,       // GameSession::set_ai_difficulty(value)
    SetPresentationRateLock,  // GameSession::set_presentation_rate_lock(flag): cinematic pacing (TSW shot, battle cam)
};

struct ControlRequest {
    ControlOpKind kind = ControlOpKind::None;
    bool flag = false;
    SimHold gate_hold = SimHold::None;
    int32_t value = 0;  // SetGameSpeed's index, SetAiDifficulty's difficulty
};

struct AdmissionRequest {
    RequestId id = kNoRequestId;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    bool is_control = false;
    ControlRequest control;
    commands::EventData event;
    std::optional<StableObjectRef> actor_ref;   // #1936: optional actor identity/owner check (e.g. fleet or hero)
    std::optional<StableObjectRef> target_ref;  // optional target identity/owner check (e.g. planet or structure)
    std::vector<uint32_t> predicted_selection;
    uint32_t rename_object = 0;
    std::string rename_name;
    bool is_gameplay_feedback = false;
    // #1936: galactic special-dialog & battle-choice admission guards (0 / false = unchecked).
    uint32_t expected_special_dialog_kind = 0;
    uint64_t expected_special_dialog_frame = 0;
    bool close_special_dialog_on_schedule = false;
    bool require_battle_choice_pending = false;
    bool is_begin_linked = false;
    uint8_t battle_choice_value = 0;
    std::string story_buy_black_market_item;
};

enum class AckStage : uint8_t {
    Accepted = 0,   // enqueued into bounded inbox with reserved reply capacity (not yet scheduled)
    Scheduled = 1,  // admitted to CommandScheduler with actual (sequence, effect_tick)
    Refused = 2,    // refused at enqueue or at owner admission
};

enum class GameplayOutcome : uint8_t {
    Pending = 0,        // effect_tick has not drained yet
    Applied = 1,        // drained and accepted by simulation rules on effect_tick
    RejectedBySim = 2,  // drained on effect_tick and rejected by simulation rules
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
    std::string rename_name{};
    GameplayOutcome gameplay_outcome = GameplayOutcome::Pending;
    bool is_gameplay_feedback = false;

    bool accepted() const noexcept { return stage == AckStage::Accepted; }
    bool scheduled() const noexcept { return stage == AckStage::Scheduled; }
    bool refused() const noexcept { return stage == AckStage::Refused; }
};

struct AdmissionStats {
    uint64_t accepted = 0;
    uint64_t scheduled = 0;
    uint64_t refused_full = 0;
    uint64_t refused_bytes = 0;
    uint64_t refused_feedback_pending = 0;
    uint64_t refused_cancelled = 0;
    uint64_t refused_stale_gen = 0;
    uint64_t refused_stale_mode = 0;
    uint64_t refused_stale_target = 0;
    uint64_t refused_owner_changed = 0;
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

// Payload byte accounting used by CommandAdmissionQueue's bounded byte budgets.
size_t request_payload_bytes(const AdmissionRequest& req) noexcept;
size_t reply_payload_bytes(const AdmissionAck& ack) noexcept;

// Validates `ref` against `store`: object must exist, be active, match slot+generation (if non-zero), and match type (if set).
bool validate_stable_target(const objects::ObjectStore& store, const StableObjectRef& ref) noexcept;

// #1936: Validates `ref` against `session`'s active ObjectStore and GalacticSim (catching planet/fleet/object owner
// changes even when ObjectHandle generation is unchanged). Returns AdmissionRefusal::None, StaleTarget, or OwnerChanged.
AdmissionRefusal validate_galactic_stable_target(const GameSession& session, const StableObjectRef& ref) noexcept;

// Thread-safe bounded FIFO admission queue with reserved reply capacity (both request count and payload bytes),
// gameplay feedback non-overtaking barrier, and out-of-band cancellation independent of queue saturation.
// Invariants:
//   * replies_.size() + reserved_replies_ <= reply_capacity_ at all times (0 replies dropped).
//   * reply_byte_capacity_ == 0 || reply_bytes_ + reserved_reply_bytes_ <= reply_byte_capacity_.
//   * Newer player orders cannot overtake pending gameplay feedback.
class CommandAdmissionQueue {
public:
    explicit CommandAdmissionQueue(size_t inbox_capacity = 64, size_t reply_capacity = 128,
                                   size_t inbox_byte_capacity = 64u * 1024u,
                                   size_t reply_byte_capacity = 128u * 1024u);

    void reset();
    void set_capacities(size_t inbox_capacity, size_t reply_capacity);
    void set_byte_capacities(size_t inbox_byte_capacity, size_t reply_byte_capacity);
    size_t inbox_capacity() const;
    size_t reply_capacity() const;
    size_t inbox_byte_capacity() const;
    size_t reply_byte_capacity() const;
    size_t inbox_size() const;
    size_t reply_size() const;
    size_t reserved_replies() const;
    size_t inbox_bytes() const;
    size_t reply_bytes() const;
    size_t reserved_reply_bytes() const;
    size_t retained_bytes() const;
    size_t peak_inbox_size() const;
    size_t peak_reply_size() const;
    size_t peak_inbox_bytes() const;
    size_t peak_reply_bytes() const;
    size_t peak_retained_bytes() const;

    // Out-of-band cancellation: lock-free, always succeeds immediately regardless of inbox/reply saturation.
    void request_cancel() noexcept;
    void clear_cancel() noexcept;
    bool cancel_requested() const noexcept;

    // Explicit gameplay feedback barrier (synced with published/acknowledged gameplay feedback cursors).
    // While published > acknowledged, newer player orders are explicitly refused with AdmissionRefusal::FeedbackPending so
    // they cannot overtake that feedback. Feedback already in this queue refuses nothing: the FIFO keeps it first.
    void note_published_feedback_cursor(uint64_t cursor);
    void acknowledge_feedback_cursor(uint64_t cursor);
    size_t pending_gameplay_feedback_count() const;
    bool has_pending_gameplay_feedback() const;

    // Enqueues one command, control, or gameplay feedback request. Returns Accepted (with assigned RequestId and
    // reserved reply slot + bytes) or Refused immediately on cancellation, pending gameplay feedback barrier, or
    // inbox/reply count/byte saturation.
    AdmissionAck enqueue(AdmissionRequest req);

    // Helper factories for common requests.
    AdmissionAck enqueue_command(uint64_t session_gen, uint64_t mode_instance, commands::EventData ev,
                                 std::optional<StableObjectRef> target_ref = std::nullopt,
                                 std::vector<uint32_t> predicted_selection = {},
                                 uint32_t rename_object = 0, std::string rename_name = {});
    AdmissionAck enqueue_gameplay_feedback(uint64_t session_gen, uint64_t mode_instance, commands::EventData ev,
                                           std::optional<StableObjectRef> target_ref = std::nullopt,
                                           std::vector<uint32_t> predicted_selection = {},
                                           uint32_t rename_object = 0, std::string rename_name = {});
    AdmissionAck enqueue_control(uint64_t session_gen, uint64_t mode_instance, ControlRequest ctrl);

    // Drains all currently queued requests in strict FIFO arrival order on the simulation owner.
    // Validates session_generation, mode_instance and stable target identity before admitting to GameSession.
    // Always safe to call while paused so controls (Resume, SingleStep, FastForward, GateHold) are serviced during pause.
    AdmissionDrainSummary drain_on_owner(GameSession& session, uint64_t active_generation, uint64_t active_mode_instance);

    // Consumes all ready replies in FIFO order, freeing reply capacity and clearing consumed gameplay feedback.
    void take_replies(std::vector<AdmissionAck>& out);

    // Marks gameplay outcomes for previously scheduled requests once `drained_tick` has run (distinct from scheduling).
    static GameplayOutcome classify_gameplay_outcome(uint64_t effect_tick, uint64_t drained_tick, bool sim_rejected) noexcept;

    AdmissionStats stats() const;

private:
    struct QueuedRequest {
        AdmissionRequest req;
        size_t req_bytes = 0;
        size_t reserved_reply_bytes = 0;
    };

    bool has_pending_gameplay_feedback_locked() const noexcept;

    mutable std::mutex mu_;
    std::atomic<bool> cancelled_{false};
    size_t inbox_capacity_ = 64;
    size_t reply_capacity_ = 128;
    size_t inbox_byte_capacity_ = 64u * 1024u;
    size_t reply_byte_capacity_ = 128u * 1024u;
    RequestId next_id_ = 1;
    std::deque<QueuedRequest> inbox_;
    std::deque<AdmissionAck> replies_;
    size_t reserved_replies_ = 0;
    size_t inbox_bytes_ = 0;
    size_t reply_bytes_ = 0;
    size_t reserved_reply_bytes_ = 0;
    size_t peak_inbox_size_ = 0;
    size_t peak_reply_size_ = 0;
    size_t peak_inbox_bytes_ = 0;
    size_t peak_reply_bytes_ = 0;
    size_t peak_retained_bytes_ = 0;
    size_t pending_feedback_in_inbox_ = 0;
    size_t pending_feedback_draining_ = 0;
    size_t pending_feedback_in_replies_ = 0;
    uint64_t published_feedback_cursor_ = 0;
    uint64_t acknowledged_feedback_cursor_ = 0;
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
    // #2284: a control group assigned by request `req_id`, until the simulation has it (in a pause: after Resume).
    void on_local_group(RequestId req_id, uint8_t group, std::vector<uint32_t> ids);
    const std::vector<uint32_t>* local_group(uint8_t group) const noexcept;  // null: the published one counts
    // Called when a scheduler ack or refusal arrives for any request. Returns true if local selection changed.
    bool on_ack(const AdmissionAck& ack, std::span<const uint32_t> authoritative_selection);
    // Called when a tick snapshot/frame publishes authoritative selection. Returns true if local selection changed.
    bool on_published_tick(uint64_t published_tick, std::span<const uint32_t> authoritative_selection);
    // Replaces local selection directly (e.g. non-command UI sync when no request is pending).
    void set_synced(std::vector<uint32_t> synced);

    const std::vector<uint32_t>& selection() const noexcept { return local_selection_; }
    const std::vector<uint32_t>& confirmed_selection() const noexcept { return confirmed_selection_; }
    bool awaiting_ack() const noexcept { return awaiting_ack_; }
    bool awaiting_effect_tick() const noexcept { return awaiting_effect_tick_; }
    bool pending() const noexcept { return awaiting_ack_ || awaiting_effect_tick_; }
    RequestId latest_request() const noexcept { return latest_req_; }
    uint64_t effect_tick() const noexcept { return effect_tick_; }

private:
    std::vector<uint32_t> local_selection_;
    std::vector<uint32_t> confirmed_selection_;
    RequestId latest_req_ = kNoRequestId;
    uint64_t effect_tick_ = 0;
    bool awaiting_ack_ = false;
    bool awaiting_effect_tick_ = false;
    struct LocalGroup {
        RequestId request = kNoRequestId;  // none: no local group
        uint64_t effect_tick = UINT64_MAX;
        std::vector<uint32_t> ids;
    };
    std::array<LocalGroup, 10> groups_;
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
