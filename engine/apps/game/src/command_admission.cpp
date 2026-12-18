// #1915 (06): correlated command and control admission, bounded inbox with reserved reply capacity, stable target
// validation, and selection reconciliation on actual scheduler acknowledgements.
#include "alamo/game/command_admission.hpp"

#include <algorithm>
#include <utility>

#include "alamo/game/game_session.hpp"

namespace alamo::game {

const char* admission_refusal_name(AdmissionRefusal r) noexcept {
    switch (r) {
        case AdmissionRefusal::None: return "none";
        case AdmissionRefusal::InboxFull: return "inbox full";
        case AdmissionRefusal::NoSession: return "no session";
        case AdmissionRefusal::ReplayActive: return "replay active";
        case AdmissionRefusal::StaleGeneration: return "stale session generation";
        case AdmissionRefusal::StaleMode: return "stale mode instance";
        case AdmissionRefusal::StaleTarget: return "stale target";
        case AdmissionRefusal::SchedulerRejected: return "scheduler rejected";
        case AdmissionRefusal::UnsupportedControl: return "unsupported control";
    }
    return "?";
}

bool validate_stable_target(const objects::ObjectStore& store, const StableObjectRef& ref) noexcept {
    if (!ref.valid()) return true;
    const objects::ObjectHandle h = store.find(ref.id);
    if (!store.active(h)) return false;
    if (ref.creation_gen != 0 && (h.slot() != ref.slot || h.generation() != ref.creation_gen)) return false;
    if (ref.type != objects::kNone && store.type(h) != ref.type) return false;
    return true;
}

CommandAdmissionQueue::CommandAdmissionQueue(size_t inbox_capacity, size_t reply_capacity) {
    set_capacities(inbox_capacity, reply_capacity);
}

void CommandAdmissionQueue::reset() {
    std::lock_guard<std::mutex> lk(mu_);
    inbox_.clear();
    replies_.clear();
    reserved_replies_ = 0;
    ++reset_epoch_;
    stats_ = {};
}

void CommandAdmissionQueue::set_capacities(size_t inbox_capacity, size_t reply_capacity) {
    std::lock_guard<std::mutex> lk(mu_);
    inbox_capacity_ = std::max<size_t>(1, inbox_capacity);
    reply_capacity_ = std::max<size_t>(inbox_capacity_, reply_capacity);
}

size_t CommandAdmissionQueue::inbox_capacity() const {
    std::lock_guard<std::mutex> lk(mu_);
    return inbox_capacity_;
}

size_t CommandAdmissionQueue::reply_capacity() const {
    std::lock_guard<std::mutex> lk(mu_);
    return reply_capacity_;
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

AdmissionAck CommandAdmissionQueue::enqueue(AdmissionRequest req) {
    std::lock_guard<std::mutex> lk(mu_);
    if (req.id == kNoRequestId) req.id = next_id_++;
    AdmissionAck ack;
    ack.id = req.id;
    ack.session_generation = req.session_generation;
    ack.mode_instance = req.mode_instance;
    ack.is_control = req.is_control;
    ack.control_kind = req.control.kind;
    ack.is_select = !req.is_control && req.event.type() == commands::EventType::Select;
    ack.rename_object = req.rename_object;
    ack.rename_name = req.rename_name;

    // Reserve reply capacity on acceptance: refuse explicitly when inbox OR reply capacity is saturated.
    if (inbox_.size() >= inbox_capacity_ || (replies_.size() + reserved_replies_) >= reply_capacity_) {
        ack.stage = AckStage::Refused;
        ack.refusal = AdmissionRefusal::InboxFull;
        ++stats_.refused_full;
        return ack;
    }

    ++reserved_replies_;
    ++stats_.accepted;
    inbox_.push_back(std::move(req));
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
    std::deque<AdmissionRequest> batch;
    uint64_t drain_epoch = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        batch.swap(inbox_);
        drain_epoch = reset_epoch_;
    }

    AdmissionDrainSummary summary;
    summary.paused = session.paused();
    std::vector<AdmissionAck> produced;
    produced.reserve(batch.size());

    auto make_base = [&](const AdmissionRequest& req) {
        AdmissionAck a;
        a.id = req.id;
        a.session_generation = req.session_generation;
        a.mode_instance = req.mode_instance;
        a.is_control = req.is_control;
        a.control_kind = req.control.kind;
        a.is_select = !req.is_control && req.event.type() == commands::EventType::Select;
        a.rename_object = req.rename_object;
        a.rename_name = req.rename_name;
        return a;
    };

    AdmissionStats delta;
    for (AdmissionRequest& req : batch) {
        ++summary.total_drained;
        AdmissionAck ack = make_base(req);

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
                    if (!session.paused() || session.replay_active()) {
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
        if (req.target_ref && req.target_ref->valid()) {
            const sim::GameMode* top = session.host().modes().top();
            if (!top || !validate_stable_target(top->primary(), *req.target_ref)) {
                ack.stage = AckStage::Refused;
                ack.refusal = AdmissionRefusal::StaleTarget;
                ++delta.refused_stale_target;
                ++summary.refused;
                produced.push_back(std::move(ack));
                continue;
            }
        }

        const commands::SubmitResult r = session.submit(std::move(req.event));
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
            ack.gameplay_outcome = GameplayOutcome::Pending;
            ++delta.scheduled;
            ++summary.commands_scheduled;
        }
        produced.push_back(std::move(ack));
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        // Each drained request releases its reserved reply slot and moves into replies_ (never dropped).
        reserved_replies_ = reserved_replies_ >= produced.size() ? (reserved_replies_ - produced.size()) : 0;
        for (AdmissionAck& a : produced) replies_.push_back(std::move(a));
        stats_.scheduled += delta.scheduled;
        stats_.refused_stale_gen += delta.refused_stale_gen;
        stats_.refused_stale_mode += delta.refused_stale_mode;
        stats_.refused_stale_target += delta.refused_stale_target;
        stats_.refused_scheduler += delta.refused_scheduler;
        stats_.refused_other += delta.refused_other;
    }
    return summary;
}

void CommandAdmissionQueue::take_replies(std::vector<AdmissionAck>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    while (!replies_.empty()) {
        out.push_back(std::move(replies_.front()));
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
    latest_req_ = kNoRequestId;
    effect_tick_ = 0;
    awaiting_ack_ = false;
    awaiting_effect_tick_ = false;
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
    if (!ack.is_select || ack.id == kNoRequestId) return false;
    // Ignore stale acknowledgements / refusals for superseded local selections.
    if (ack.id != latest_req_) return false;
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
        local_selection_ = std::move(synced);
        return changed;
    }
    return false;
}

bool SelectionReconciler::on_published_tick(uint64_t published_tick, std::span<const uint32_t> authoritative_selection) {
    if (awaiting_ack_) return false;
    if (awaiting_effect_tick_ && published_tick < effect_tick_) return false;
    awaiting_effect_tick_ = false;
    std::vector<uint32_t> synced(authoritative_selection.begin(), authoritative_selection.end());
    std::sort(synced.begin(), synced.end());
    const bool changed = synced != local_selection_;
    local_selection_ = std::move(synced);
    return changed;
}

void SelectionReconciler::set_synced(std::vector<uint32_t> synced) {
    std::sort(synced.begin(), synced.end());
    local_selection_ = std::move(synced);
    awaiting_ack_ = false;
    awaiting_effect_tick_ = false;
}

}  // namespace alamo::game
