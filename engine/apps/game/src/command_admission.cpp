// #1915 (06) / #1922 (10): correlated command and control admission, bounded inbox & payload byte budgets with
// reserved reply capacity, gameplay feedback non-overtaking barrier, out-of-band cancellation, stable target
// validation, and selection reconciliation on actual scheduler acknowledgements.
#include "alamo/game/command_admission.hpp"

#include <algorithm>
#include <utility>

#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/game/game_session.hpp"

namespace alamo::game {

namespace {

size_t event_payload_bytes(const commands::EventData& ev) noexcept {
    size_t total = 0;
    const size_t n = ev.field_count();
    for (size_t i = 0; i < n; ++i) {
        const commands::FieldValue& fv = ev.value(i);
        total += sizeof(fv.u);
        total += fv.ids.size() * sizeof(uint32_t);
        total += fv.bytes.size();
        total += fv.wide.size() * sizeof(char16_t);
    }
    return total;
}

}  // namespace

const char* admission_refusal_name(AdmissionRefusal r) noexcept {
    switch (r) {
        case AdmissionRefusal::None: return "none";
        case AdmissionRefusal::InboxFull: return "inbox full";
        case AdmissionRefusal::PayloadBudgetFull: return "payload byte budget full";
        case AdmissionRefusal::FeedbackPending: return "gameplay feedback pending";
        case AdmissionRefusal::Cancelled: return "cancelled";
        case AdmissionRefusal::NoSession: return "no session";
        case AdmissionRefusal::ReplayActive: return "replay active";
        case AdmissionRefusal::StaleGeneration: return "stale session generation";
        case AdmissionRefusal::StaleMode: return "stale mode instance";
        case AdmissionRefusal::StaleTarget: return "stale target";
        case AdmissionRefusal::OwnerChanged: return "owner changed";
        case AdmissionRefusal::SchedulerRejected: return "scheduler rejected";
        case AdmissionRefusal::UnsupportedControl: return "unsupported control";
    }
    return "?";
}

size_t request_payload_bytes(const AdmissionRequest& req) noexcept {
    size_t total = 0;
    if (!req.is_control) {
        total += event_payload_bytes(req.event);
    }
    total += req.predicted_selection.size() * sizeof(uint32_t);
    total += req.rename_name.size();
    total += req.story_buy_black_market_item.size();
    return total;
}

size_t reply_payload_bytes(const AdmissionAck& ack) noexcept {
    return ack.rename_name.size();
}

bool validate_stable_target(const objects::ObjectStore& store, const StableObjectRef& ref) noexcept {
    if (!ref.valid()) return true;
    const objects::ObjectHandle h = store.find(ref.id);
    if (!store.active(h)) return false;
    if (ref.creation_gen != 0 && (h.slot() != ref.slot || h.generation() != ref.creation_gen)) return false;
    if (ref.type != objects::kNone && store.type(h) != ref.type) return false;
    if (ref.expected_owner != StableObjectRef::kOwnerUnchecked && store.owner(h) != ref.expected_owner) return false;
    return true;
}

AdmissionRefusal validate_galactic_stable_target(const GameSession& session, const StableObjectRef& ref) noexcept {
    if (!ref.valid()) return AdmissionRefusal::None;
    const sim::GameMode* top = session.host().modes().top();
    if (!top) return AdmissionRefusal::StaleTarget;
    const objects::ObjectStore& store = top->primary();
    const objects::ObjectHandle h = store.find(ref.id);
    if (!store.active(h)) return AdmissionRefusal::StaleTarget;
    if (ref.creation_gen != 0 && (h.slot() != ref.slot || h.generation() != ref.creation_gen))
        return AdmissionRefusal::StaleTarget;
    if (ref.type != objects::kNone && store.type(h) != ref.type) return AdmissionRefusal::StaleTarget;
    if (ref.expected_owner != StableObjectRef::kOwnerUnchecked) {
        int32_t live_owner = store.owner(h);
        if (!top->tactical()) {
            if (const galactic::GalacticSim* g = session.galaxy()) {
                bool matched = false;
                for (const galactic::PlanetState& ps : g->planets()) {
                    if (ps.object == h) {
                        live_owner = ps.owner;
                        matched = true;
                        break;
                    }
                }
                if (!matched) {
                    for (const galactic::FleetState& fl : g->fleets()) {
                        if (fl.alive && fl.object == h) {
                            live_owner = fl.owner;
                            break;
                        }
                    }
                }
            }
        }
        if (live_owner != ref.expected_owner) return AdmissionRefusal::OwnerChanged;
    }
    return AdmissionRefusal::None;
}

CommandAdmissionQueue::CommandAdmissionQueue(size_t inbox_capacity, size_t reply_capacity,
                                             size_t inbox_byte_capacity, size_t reply_byte_capacity) {
    set_capacities(inbox_capacity, reply_capacity);
    set_byte_capacities(inbox_byte_capacity, reply_byte_capacity);
}

void CommandAdmissionQueue::reset() {
    std::lock_guard<std::mutex> lk(mu_);
    cancelled_.store(false, std::memory_order_release);
    inbox_.clear();
    replies_.clear();
    reserved_replies_ = 0;
    inbox_bytes_ = 0;
    reply_bytes_ = 0;
    reserved_reply_bytes_ = 0;
    peak_inbox_size_ = 0;
    peak_reply_size_ = 0;
    peak_inbox_bytes_ = 0;
    peak_reply_bytes_ = 0;
    peak_retained_bytes_ = 0;
    pending_feedback_in_inbox_ = 0;
    pending_feedback_draining_ = 0;
    pending_feedback_in_replies_ = 0;
    published_feedback_cursor_ = 0;
    acknowledged_feedback_cursor_ = 0;
    ++reset_epoch_;
    stats_ = {};
}

void CommandAdmissionQueue::set_capacities(size_t inbox_capacity, size_t reply_capacity) {
    std::lock_guard<std::mutex> lk(mu_);
    inbox_capacity_ = std::max<size_t>(1, inbox_capacity);
    reply_capacity_ = std::max<size_t>(inbox_capacity_, reply_capacity);
}

void CommandAdmissionQueue::set_byte_capacities(size_t inbox_byte_capacity, size_t reply_byte_capacity) {
    std::lock_guard<std::mutex> lk(mu_);
    inbox_byte_capacity_ = inbox_byte_capacity;
    reply_byte_capacity_ = reply_byte_capacity;
}

size_t CommandAdmissionQueue::inbox_capacity() const {
    std::lock_guard<std::mutex> lk(mu_);
    return inbox_capacity_;
}

size_t CommandAdmissionQueue::reply_capacity() const {
    std::lock_guard<std::mutex> lk(mu_);
    return reply_capacity_;
}

size_t CommandAdmissionQueue::inbox_byte_capacity() const {
    std::lock_guard<std::mutex> lk(mu_);
    return inbox_byte_capacity_;
}

size_t CommandAdmissionQueue::reply_byte_capacity() const {
    std::lock_guard<std::mutex> lk(mu_);
    return reply_byte_capacity_;
}

size_t CommandAdmissionQueue::inbox_size() const {
    std::lock_guard<std::mutex> lk(mu_);
    return inbox_.size();
}

size_t CommandAdmissionQueue::reply_size() const {
    std::lock_guard<std::mutex> lk(mu_);
    return replies_.size();
}

size_t CommandAdmissionQueue::reserved_replies() const {
    std::lock_guard<std::mutex> lk(mu_);
    return reserved_replies_;
}

size_t CommandAdmissionQueue::inbox_bytes() const {
    std::lock_guard<std::mutex> lk(mu_);
    return inbox_bytes_;
}

size_t CommandAdmissionQueue::reply_bytes() const {
    std::lock_guard<std::mutex> lk(mu_);
    return reply_bytes_;
}

size_t CommandAdmissionQueue::reserved_reply_bytes() const {
    std::lock_guard<std::mutex> lk(mu_);
    return reserved_reply_bytes_;
}

size_t CommandAdmissionQueue::retained_bytes() const {
    std::lock_guard<std::mutex> lk(mu_);
    return inbox_bytes_ + reply_bytes_;
}

size_t CommandAdmissionQueue::peak_inbox_size() const {
    std::lock_guard<std::mutex> lk(mu_);
    return peak_inbox_size_;
}

size_t CommandAdmissionQueue::peak_reply_size() const {
    std::lock_guard<std::mutex> lk(mu_);
    return peak_reply_size_;
}

size_t CommandAdmissionQueue::peak_inbox_bytes() const {
    std::lock_guard<std::mutex> lk(mu_);
    return peak_inbox_bytes_;
}

size_t CommandAdmissionQueue::peak_reply_bytes() const {
    std::lock_guard<std::mutex> lk(mu_);
    return peak_reply_bytes_;
}

size_t CommandAdmissionQueue::peak_retained_bytes() const {
    std::lock_guard<std::mutex> lk(mu_);
    return peak_retained_bytes_;
}

void CommandAdmissionQueue::request_cancel() noexcept {
    cancelled_.store(true, std::memory_order_release);
}

void CommandAdmissionQueue::clear_cancel() noexcept {
    cancelled_.store(false, std::memory_order_release);
}

bool CommandAdmissionQueue::cancel_requested() const noexcept {
    return cancelled_.load(std::memory_order_acquire);
}

void CommandAdmissionQueue::note_published_feedback_cursor(uint64_t cursor) {
    std::lock_guard<std::mutex> lk(mu_);
    if (cursor > published_feedback_cursor_) published_feedback_cursor_ = cursor;
}

void CommandAdmissionQueue::acknowledge_feedback_cursor(uint64_t cursor) {
    std::lock_guard<std::mutex> lk(mu_);
    if (cursor > acknowledged_feedback_cursor_) acknowledged_feedback_cursor_ = cursor;
}

bool CommandAdmissionQueue::has_pending_gameplay_feedback_locked() const noexcept {
    return pending_feedback_in_inbox_ > 0 || pending_feedback_draining_ > 0 ||
           pending_feedback_in_replies_ > 0 || published_feedback_cursor_ > acknowledged_feedback_cursor_;
}

size_t CommandAdmissionQueue::pending_gameplay_feedback_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    const size_t cursor_pending =
        (published_feedback_cursor_ > acknowledged_feedback_cursor_)
            ? static_cast<size_t>(published_feedback_cursor_ - acknowledged_feedback_cursor_)
            : 0;
    return pending_feedback_in_inbox_ + pending_feedback_draining_ + pending_feedback_in_replies_ + cursor_pending;
}

bool CommandAdmissionQueue::has_pending_gameplay_feedback() const {
    std::lock_guard<std::mutex> lk(mu_);
    return has_pending_gameplay_feedback_locked();
}

AdmissionAck CommandAdmissionQueue::enqueue(AdmissionRequest req) {
    std::lock_guard<std::mutex> lk(mu_);
    if (req.id == kNoRequestId) req.id = next_id_++;
    AdmissionAck ack;
    ack.id = req.id;
    ack.session_generation = req.session_generation;
    ack.mode_instance = req.mode_instance;
    ack.is_control = req.is_control;
    ack.control_kind = req.control.kind;
    ack.rename_object = req.rename_object;
    ack.rename_name = req.rename_name;
    ack.is_gameplay_feedback = req.is_gameplay_feedback;

    // Out-of-band cancellation takes precedence regardless of queue fullness or feedback barriers.
    if (cancelled_.load(std::memory_order_acquire)) {
        ack.stage = AckStage::Refused;
        ack.refusal = AdmissionRefusal::Cancelled;
        ++stats_.refused_cancelled;
        return ack;
    }

    // Feedback in this queue is always scheduled before a newer order, so the order waits behind it (#2155). Feedback that
    // was published but not acknowledged is not in the queue yet: a newer order would overtake it.
    if (!req.is_control && !req.is_gameplay_feedback && published_feedback_cursor_ > acknowledged_feedback_cursor_) {
        ack.stage = AckStage::Refused;
        ack.refusal = AdmissionRefusal::FeedbackPending;
        ++stats_.refused_feedback_pending;
        return ack;
    }

    // Reserve reply slot capacity on acceptance: refuse explicitly when inbox OR reply slot capacity is saturated.
    if (inbox_.size() >= inbox_capacity_ || (replies_.size() + reserved_replies_) >= reply_capacity_) {
        ack.stage = AckStage::Refused;
        ack.refusal = AdmissionRefusal::InboxFull;
        ++stats_.refused_full;
        return ack;
    }

    // Bound inbox AND reserved reply payload bytes on acceptance so replies can never be dropped or exceed budget.
    const size_t req_bytes = request_payload_bytes(req);
    const size_t rep_bytes = reply_payload_bytes(ack);
    const bool inbox_bytes_exceeded =
        inbox_byte_capacity_ > 0 && (req_bytes > inbox_byte_capacity_ || inbox_bytes_ > inbox_byte_capacity_ - req_bytes);
    const size_t total_reply_bytes = reply_bytes_ + reserved_reply_bytes_;
    const bool reply_bytes_exceeded =
        reply_byte_capacity_ > 0 &&
        (rep_bytes > reply_byte_capacity_ || total_reply_bytes > reply_byte_capacity_ - rep_bytes);
    if (inbox_bytes_exceeded || reply_bytes_exceeded) {
        ack.stage = AckStage::Refused;
        ack.refusal = AdmissionRefusal::PayloadBudgetFull;
        ++stats_.refused_bytes;
        return ack;
    }

    ++reserved_replies_;
    reserved_reply_bytes_ += rep_bytes;
    inbox_bytes_ += req_bytes;
    if (req.is_gameplay_feedback) ++pending_feedback_in_inbox_;
    ++stats_.accepted;
    inbox_.push_back(QueuedRequest{std::move(req), req_bytes, rep_bytes});

    if (inbox_.size() > peak_inbox_size_) peak_inbox_size_ = inbox_.size();
    if (inbox_bytes_ > peak_inbox_bytes_) peak_inbox_bytes_ = inbox_bytes_;
    const size_t retained = inbox_bytes_ + reply_bytes_;
    if (retained > peak_retained_bytes_) peak_retained_bytes_ = retained;

    ack.stage = AckStage::Accepted;
    ack.refusal = AdmissionRefusal::None;
    return ack;
}

AdmissionAck CommandAdmissionQueue::enqueue_command(uint64_t session_gen, uint64_t mode_instance, commands::EventData ev,
                                                    std::optional<StableObjectRef> target_ref,
                                                    std::vector<uint32_t> predicted_selection,
                                                    uint32_t rename_object, std::string rename_name) {
    AdmissionRequest req;
    req.session_generation = session_gen;
    req.mode_instance = mode_instance;
    req.is_control = false;
    req.event = std::move(ev);
    req.target_ref = target_ref;
    req.predicted_selection = std::move(predicted_selection);
    req.rename_object = rename_object;
    req.rename_name = std::move(rename_name);
    req.is_gameplay_feedback = false;
    return enqueue(std::move(req));
}

AdmissionAck CommandAdmissionQueue::enqueue_gameplay_feedback(uint64_t session_gen, uint64_t mode_instance,
                                                              commands::EventData ev,
                                                              std::optional<StableObjectRef> target_ref,
                                                              std::vector<uint32_t> predicted_selection,
                                                              uint32_t rename_object, std::string rename_name) {
    AdmissionRequest req;
    req.session_generation = session_gen;
    req.mode_instance = mode_instance;
    req.is_control = false;
    req.event = std::move(ev);
    req.target_ref = target_ref;
    req.predicted_selection = std::move(predicted_selection);
    req.rename_object = rename_object;
    req.rename_name = std::move(rename_name);
    req.is_gameplay_feedback = true;
    return enqueue(std::move(req));
}

AdmissionAck CommandAdmissionQueue::enqueue_control(uint64_t session_gen, uint64_t mode_instance, ControlRequest ctrl) {
    AdmissionRequest req;
    req.session_generation = session_gen;
    req.mode_instance = mode_instance;
    req.is_control = true;
    req.control = ctrl;
    return enqueue(std::move(req));
}

AdmissionDrainSummary CommandAdmissionQueue::drain_on_owner(GameSession& session, uint64_t active_generation,
                                                            uint64_t active_mode_instance) {
    std::deque<QueuedRequest> batch;
    uint64_t drain_epoch = 0;
    size_t batch_feedback_count = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        batch.swap(inbox_);
        inbox_bytes_ = 0;
        batch_feedback_count = pending_feedback_in_inbox_;
        pending_feedback_draining_ += batch_feedback_count;
        pending_feedback_in_inbox_ = 0;
        drain_epoch = reset_epoch_;
    }

    const size_t batch_count = batch.size();
    size_t batch_reserved_reply_bytes = 0;
    for (const QueuedRequest& qreq : batch) {
        batch_reserved_reply_bytes += qreq.reserved_reply_bytes;
    }

    // Roll back draining/reserved counters if session admission or reply allocation exits via exception.
    struct DrainRollbackGuard {
        CommandAdmissionQueue& self;
        uint64_t epoch = 0;
        size_t count = 0;
        size_t feedback_count = 0;
        size_t reserved_bytes = 0;
        bool committed = false;

        ~DrainRollbackGuard() noexcept {
            if (committed) return;
            try {
                std::lock_guard<std::mutex> lk(self.mu_);
                if (self.reset_epoch_ == epoch) {
                    self.pending_feedback_draining_ = (self.pending_feedback_draining_ >= feedback_count)
                                                          ? (self.pending_feedback_draining_ - feedback_count)
                                                          : 0;
                    self.reserved_replies_ =
                        (self.reserved_replies_ >= count) ? (self.reserved_replies_ - count) : 0;
                    self.reserved_reply_bytes_ = (self.reserved_reply_bytes_ >= reserved_bytes)
                                                     ? (self.reserved_reply_bytes_ - reserved_bytes)
                                                     : 0;
                }
            } catch (...) {
            }
        }
    };
    DrainRollbackGuard rollback{*this, drain_epoch, batch_count, batch_feedback_count, batch_reserved_reply_bytes,
                                false};

    AdmissionDrainSummary summary;
    summary.paused = session.paused();
    std::vector<AdmissionAck> produced;
    produced.reserve(batch_count);

    auto make_base = [&](const AdmissionRequest& req) {
        AdmissionAck a;
        a.id = req.id;
        a.session_generation = req.session_generation;
        a.mode_instance = req.mode_instance;
        a.is_control = req.is_control;
        a.control_kind = req.control.kind;
        a.rename_object = req.rename_object;
        a.rename_name = req.rename_name;
        a.is_gameplay_feedback = req.is_gameplay_feedback;
        return a;
    };

    AdmissionStats delta;
    for (QueuedRequest& qreq : batch) {
        AdmissionRequest& req = qreq.req;

        ++summary.total_drained;
        AdmissionAck ack = make_base(req);

        if (cancelled_.load(std::memory_order_acquire)) {
            ack.stage = AckStage::Refused;
            ack.refusal = AdmissionRefusal::Cancelled;
            ++delta.refused_cancelled;
            ++summary.refused;
            produced.push_back(std::move(ack));
            continue;
        }
        if (!session.started()) {
            ack.stage = AckStage::Refused;
            ack.refusal = AdmissionRefusal::NoSession;
            ++delta.refused_other;
            ++summary.refused;
            produced.push_back(std::move(ack));
            continue;
        }
        if (req.session_generation != 0 && req.session_generation != active_generation) {
            ack.stage = AckStage::Refused;
            ack.refusal = AdmissionRefusal::StaleGeneration;
            ++delta.refused_stale_gen;
            ++summary.refused;
            produced.push_back(std::move(ack));
            continue;
        }
        if (req.mode_instance != 0 && req.mode_instance != active_mode_instance) {
            ack.stage = AckStage::Refused;
            ack.refusal = AdmissionRefusal::StaleMode;
            ++delta.refused_stale_mode;
            ++summary.refused;
            produced.push_back(std::move(ack));
            continue;
        }

        if (req.is_control) {
            ++summary.controls_serviced;
            switch (req.control.kind) {
                case ControlOpKind::Pause: {
                    if (session.replay_active()) {
                        ack.stage = AckStage::Refused;
                        ack.refusal = AdmissionRefusal::ReplayActive;
                        ++delta.refused_other;
                        ++summary.refused;
                        break;
                    }
                    const commands::SubmitResult r = session.submit_pause(true);
                    if (!r.ok()) {
                        ack.stage = AckStage::Refused;
                        ack.refusal = AdmissionRefusal::SchedulerRejected;
                        ack.reject_reason = r.status;
                        ++delta.refused_scheduler;
                        ++summary.refused;
                    } else {
                        ack.stage = AckStage::Scheduled;
                        ack.sequence = r.sequence;
                        ack.effect_tick = r.scheduled_tick;
                        ++delta.scheduled;
                        ++summary.commands_scheduled;
                    }
                    summary.paused = session.paused();
                    break;
                }
                case ControlOpKind::Resume: {
                    if (session.replay_active()) {
                        ack.stage = AckStage::Refused;
                        ack.refusal = AdmissionRefusal::ReplayActive;
                        ++delta.refused_other;
                        ++summary.refused;
                        break;
                    }
                    // Clear the resume hold BEFORE its command drains on the next tick.
                    const bool was_paused = session.pause_requested();
                    const commands::SubmitResult r = session.submit_pause(false);
                    if (!r.ok()) {
                        ack.stage = AckStage::Refused;
                        ack.refusal = AdmissionRefusal::SchedulerRejected;
                        ack.reject_reason = r.status;
                        ++delta.refused_scheduler;
                        ++summary.refused;
                    } else {
                        ack.stage = AckStage::Scheduled;
                        ack.sequence = r.sequence;
                        ack.effect_tick = r.scheduled_tick;
                        ack.resume_hold_cleared = was_paused && !session.paused();
                        summary.resume_hold_cleared = summary.resume_hold_cleared || ack.resume_hold_cleared;
                        ++delta.scheduled;
                        ++summary.commands_scheduled;
                    }
                    summary.paused = session.paused();
                    break;
                }
                case ControlOpKind::SingleStep: {
                    if (!session.stopped() || session.replay_active()) {
                        ack.stage = AckStage::Refused;
                        ack.refusal = AdmissionRefusal::UnsupportedControl;
                        ++delta.refused_other;
                        ++summary.refused;
                    } else {
                        summary.single_step_requested = true;
                        ack.stage = AckStage::Scheduled;
                        ack.effect_tick = session.host().frame() + 1;
                        ++delta.scheduled;
                    }
                    break;
                }
                case ControlOpKind::SetFastForward: {
                    session.set_fast_forward(req.control.flag);
                    ack.stage = AckStage::Scheduled;
                    ack.effect_tick = session.host().frame();
                    ++delta.scheduled;
                    break;
                }
                case ControlOpKind::SetFleetCohesion: {
                    const commands::SubmitResult r = session.submit_fleet_cohesion(req.control.flag);
                    if (!r.ok()) {
                        ack.stage = AckStage::Refused;
                        ack.refusal = AdmissionRefusal::SchedulerRejected;
                        ack.reject_reason = r.status;
                        ++delta.refused_scheduler;
                        ++summary.refused;
                    } else {
                        ack.stage = AckStage::Scheduled;
                        ack.sequence = r.sequence;
                        ack.effect_tick = r.scheduled_tick;
                        ++delta.scheduled;
                        ++summary.commands_scheduled;
                    }
                    break;
                }
                case ControlOpKind::SetGateHold: {
                    summary.gate_hold_update = req.control.gate_hold;
                    ack.stage = AckStage::Scheduled;
                    ack.effect_tick = session.host().frame();
                    ++delta.scheduled;
                    break;
                }
                case ControlOpKind::CloseSpecialDialog: {
                    session.close_special_dialog();
                    ack.stage = AckStage::Scheduled;
                    ack.effect_tick = session.host().frame();
                    ++delta.scheduled;
                    break;
                }
                case ControlOpKind::PauseForStory: {
                    if (session.replay_active() || !session.pause_for_story()) {
                        ack.stage = AckStage::Refused;
                        ack.refusal = session.replay_active() ? AdmissionRefusal::ReplayActive
                                                              : AdmissionRefusal::UnsupportedControl;
                        ++delta.refused_other;
                        ++summary.refused;
                    } else {
                        ack.stage = AckStage::Scheduled;
                        ack.effect_tick = session.host().frame();
                        ++delta.scheduled;
                    }
                    summary.paused = session.paused();
                    break;
                }
                case ControlOpKind::SetGameSpeed: {
                    const uint32_t index = static_cast<uint32_t>(std::max(req.control.value, 0));
                    if (req.control.flag) session.host().pacing().set_galactic_speed(index);
                    else session.host().pacing().set_tactical_speed(index);
                    ack.stage = AckStage::Scheduled;
                    ack.effect_tick = session.host().frame();
                    ++delta.scheduled;
                    break;
                }
                case ControlOpKind::SetAlwaysAutoResolve: {
                    if (sim::CampaignBattles* cb = session.battles())
                        cb->conflicts().config().always_auto_resolve = req.control.flag;
                    ack.stage = AckStage::Scheduled;
                    ack.effect_tick = session.host().frame();
                    ++delta.scheduled;
                    break;
                }
                case ControlOpKind::SetAiDifficulty: {
                    if (!session.set_ai_difficulty(req.control.value)) {
                        ack.stage = AckStage::Refused;
                        ack.refusal = AdmissionRefusal::SchedulerRejected;
                        ++delta.refused_scheduler;
                        ++summary.refused;
                    } else {
                        ack.stage = AckStage::Scheduled;
                        ack.effect_tick = session.host().frame();
                        ++delta.scheduled;
                    }
                    break;
                }
                case ControlOpKind::SetPresentationRateLock: {
                    session.set_presentation_rate_lock(req.control.flag);
                    ack.stage = AckStage::Scheduled;
                    ack.effect_tick = session.host().frame();
                    ++delta.scheduled;
                    break;
                }
                case ControlOpKind::None: {
                    ack.stage = AckStage::Refused;
                    ack.refusal = AdmissionRefusal::UnsupportedControl;
                    ++delta.refused_other;
                    ++summary.refused;
                    break;
                }
            }
            produced.push_back(std::move(ack));
            continue;
        }

        // Gameplay command path: validate replay state and stable target identity before admitting to CommandScheduler.
        if (session.replay_active()) {
            ack.stage = AckStage::Refused;
            ack.refusal = AdmissionRefusal::ReplayActive;
            ++delta.refused_other;
            ++summary.refused;
            produced.push_back(std::move(ack));
            continue;
        }
        auto check_ref = [&](const std::optional<StableObjectRef>& ref) -> AdmissionRefusal {
            if (!ref || !ref->valid()) return AdmissionRefusal::None;
            return validate_galactic_stable_target(session, *ref);
        };
        if (const AdmissionRefusal ar = check_ref(req.actor_ref); ar != AdmissionRefusal::None) {
            ack.stage = AckStage::Refused;
            ack.refusal = ar;
            if (ar == AdmissionRefusal::OwnerChanged) ++delta.refused_owner_changed;
            else ++delta.refused_stale_target;
            ++summary.refused;
            produced.push_back(std::move(ack));
            continue;
        }
        if (const AdmissionRefusal tr = check_ref(req.target_ref); tr != AdmissionRefusal::None) {
            ack.stage = AckStage::Refused;
            ack.refusal = tr;
            if (tr == AdmissionRefusal::OwnerChanged) ++delta.refused_owner_changed;
            else ++delta.refused_stale_target;
            ++summary.refused;
            produced.push_back(std::move(ack));
            continue;
        }
        if (req.expected_special_dialog_kind != 0) {
            const SpecialDialog* dlg = session.special_dialog();
            if (!dlg || dlg->kind != req.expected_special_dialog_kind ||
                (req.expected_special_dialog_frame != 0 && dlg->frame != req.expected_special_dialog_frame)) {
                ack.stage = AckStage::Refused;
                ack.refusal = AdmissionRefusal::StaleTarget;
                ++delta.refused_stale_target;
                ++summary.refused;
                produced.push_back(std::move(ack));
                continue;
            }
        }
        if (req.require_battle_choice_pending && !session.battle_choice_pending()) {
            ack.stage = AckStage::Refused;
            ack.refusal = AdmissionRefusal::StaleTarget;
            ++delta.refused_stale_target;
            ++summary.refused;
            produced.push_back(std::move(ack));
            continue;
        }
        if (req.is_begin_linked && !session.linked_banner_pending()) {
            ack.stage = AckStage::Refused;
            ack.refusal = AdmissionRefusal::StaleTarget;
            ++delta.refused_stale_target;
            ++summary.refused;
            produced.push_back(std::move(ack));
            continue;
        }

        if (!req.story_buy_black_market_item.empty()) {
            sim::StoryUiNotification n;
            n.kind = sim::StoryUiEvent::BuyBlackMarket;
            n.player = session.local_player();
            n.name = req.story_buy_black_market_item;
            session.notify_story_ui(n);
        }

        commands::SubmitResult r;
        if (req.require_battle_choice_pending) {
            r = session.submit_battle_choice(static_cast<galactic::BattleChoice>(req.battle_choice_value));
        } else if (req.is_begin_linked) {
            r = session.submit_begin_linked();
        } else {
            r = session.submit(std::move(req.event));
        }
        if (!r.ok()) {
            ack.stage = AckStage::Refused;
            ack.refusal = AdmissionRefusal::SchedulerRejected;
            ack.reject_reason = r.status;
            ++delta.refused_scheduler;
            ++summary.refused;
        } else {
            if (req.close_special_dialog_on_schedule) session.close_special_dialog();
            ack.stage = AckStage::Scheduled;
            ack.sequence = r.sequence;
            ack.effect_tick = r.scheduled_tick;
            ack.gameplay_outcome = GameplayOutcome::Pending;
            ++delta.scheduled;
            ++summary.commands_scheduled;
        }
        produced.push_back(std::move(ack));
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        rollback.committed = true;
        if (reset_epoch_ == drain_epoch) {
            pending_feedback_draining_ = (pending_feedback_draining_ >= batch_feedback_count)
                                             ? (pending_feedback_draining_ - batch_feedback_count)
                                             : 0;
            // Each drained request releases its reserved reply slot & bytes and moves into replies_ (never dropped).
            reserved_replies_ = reserved_replies_ >= batch_count ? (reserved_replies_ - batch_count) : 0;
            reserved_reply_bytes_ = (reserved_reply_bytes_ >= batch_reserved_reply_bytes)
                                        ? (reserved_reply_bytes_ - batch_reserved_reply_bytes)
                                        : 0;
            for (AdmissionAck& a : produced) {
                reply_bytes_ += reply_payload_bytes(a);
                if (a.is_gameplay_feedback) ++pending_feedback_in_replies_;
                replies_.push_back(std::move(a));
            }
            if (replies_.size() > peak_reply_size_) peak_reply_size_ = replies_.size();
            if (reply_bytes_ > peak_reply_bytes_) peak_reply_bytes_ = reply_bytes_;
            const size_t retained = inbox_bytes_ + reply_bytes_;
            if (retained > peak_retained_bytes_) peak_retained_bytes_ = retained;

            stats_.scheduled += delta.scheduled;
            stats_.refused_cancelled += delta.refused_cancelled;
            stats_.refused_stale_gen += delta.refused_stale_gen;
            stats_.refused_stale_mode += delta.refused_stale_mode;
            stats_.refused_stale_target += delta.refused_stale_target;
            stats_.refused_owner_changed += delta.refused_owner_changed;
            stats_.refused_scheduler += delta.refused_scheduler;
            stats_.refused_other += delta.refused_other;
        }
    }
    return summary;
}

void CommandAdmissionQueue::take_replies(std::vector<AdmissionAck>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    while (!replies_.empty()) {
        AdmissionAck& front = replies_.front();
        const size_t sz = reply_payload_bytes(front);
        reply_bytes_ = (reply_bytes_ >= sz) ? (reply_bytes_ - sz) : 0;
        if (front.is_gameplay_feedback && pending_feedback_in_replies_ > 0) --pending_feedback_in_replies_;
        out.push_back(std::move(front));
        replies_.pop_front();
    }
}

GameplayOutcome CommandAdmissionQueue::classify_gameplay_outcome(uint64_t effect_tick, uint64_t drained_tick,
                                                                 bool sim_rejected) noexcept {
    if (drained_tick < effect_tick) return GameplayOutcome::Pending;
    return sim_rejected ? GameplayOutcome::RejectedBySim : GameplayOutcome::Applied;
}

AdmissionStats CommandAdmissionQueue::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    return stats_;
}

void SelectionReconciler::reset() {
    local_selection_.clear();
    confirmed_selection_.clear();
    latest_req_ = kNoRequestId;
    effect_tick_ = 0;
    awaiting_ack_ = false;
    awaiting_effect_tick_ = false;
    groups_ = {};
}

void SelectionReconciler::on_local_group(RequestId req_id, uint8_t group, std::vector<uint32_t> ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    groups_[group % groups_.size()] = {req_id, UINT64_MAX, std::move(ids)};
}

const std::vector<uint32_t>* SelectionReconciler::local_group(uint8_t group) const noexcept {
    const LocalGroup& g = groups_[group % groups_.size()];
    return g.request != kNoRequestId ? &g.ids : nullptr;
}

void SelectionReconciler::on_local_select(RequestId req_id, std::vector<uint32_t> predicted) {
    std::sort(predicted.begin(), predicted.end());
    local_selection_ = std::move(predicted);
    if (req_id != kNoRequestId) {
        latest_req_ = req_id;
        effect_tick_ = 0;
        awaiting_ack_ = true;
        awaiting_effect_tick_ = false;
    }
}

bool SelectionReconciler::on_ack(const AdmissionAck& ack, std::span<const uint32_t> authoritative_selection) {
    if (ack.id == kNoRequestId) return false;
    for (LocalGroup& g : groups_) {
        if (g.request != ack.id) continue;
        if (ack.stage == AckStage::Refused) g = {};
        else if (ack.stage == AckStage::Scheduled) g.effect_tick = ack.effect_tick;
    }
    // Ignore stale acknowledgements / refusals for superseded local selections.
    // Only the first terminal reply can settle a prediction. A repeated scheduling
    // notice after publication must not reopen the wait for its effect tick.
    if (ack.id != latest_req_ || !awaiting_ack_) return false;
    if (ack.stage == AckStage::Scheduled) {
        awaiting_ack_ = false;
        awaiting_effect_tick_ = true;
        effect_tick_ = ack.effect_tick;
        return false;
    }
    if (ack.stage == AckStage::Refused) {
        awaiting_ack_ = false;
        awaiting_effect_tick_ = false;
        effect_tick_ = 0;
        std::vector<uint32_t> synced(authoritative_selection.begin(), authoritative_selection.end());
        std::sort(synced.begin(), synced.end());
        const bool changed = synced != local_selection_;
        confirmed_selection_ = synced;
        local_selection_ = std::move(synced);
        return changed;
    }
    return false;
}

bool SelectionReconciler::on_published_tick(uint64_t published_tick, std::span<const uint32_t> authoritative_selection) {
    for (LocalGroup& g : groups_)
        if (g.request != kNoRequestId && published_tick >= g.effect_tick) g = {};
    if (awaiting_ack_) return false;
    if (awaiting_effect_tick_ && published_tick < effect_tick_) return false;
    awaiting_effect_tick_ = false;
    std::vector<uint32_t> synced(authoritative_selection.begin(), authoritative_selection.end());
    std::sort(synced.begin(), synced.end());
    const bool changed = synced != local_selection_;
    confirmed_selection_ = synced;
    local_selection_ = std::move(synced);
    return changed;
}

void SelectionReconciler::set_synced(std::vector<uint32_t> synced) {
    std::sort(synced.begin(), synced.end());
    confirmed_selection_ = synced;
    local_selection_ = std::move(synced);
    awaiting_ack_ = false;
    awaiting_effect_tick_ = false;
}

}  // namespace alamo::game
