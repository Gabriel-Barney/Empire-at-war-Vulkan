#include "alamo/game/running_game.hpp"
#include "alamo/game/live_session_host.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/save_games.hpp"
#include <cstdio>

namespace alamo::game {

bool RunningGame::accepting() const {
    return session_ || (live_ && !live_->owner_stopped());
}

uint64_t RunningGame::mode_instance() const {
    if (session_) return session_->active_mode_instance();
    return live_ ? live_->mode_instance() : 0;
}

AdmissionAck RunningGame::control(ControlRequest control) const {
    AdmissionRequest request;
    request.is_control = true;
    request.control = control;
    return order(std::move(request));
}

AdmissionAck RunningGame::order(AdmissionRequest request, const Accepted& accepted) const {
    if (!accepting())
        return {kNoRequestId, AckStage::Refused, AdmissionRefusal::NoSession, commands::RejectReason::NotScheduled};
    // Preserve a caller's observed generation and mode, including a stale one.
    if (!request.session_generation) request.session_generation = host_.session_generation;
    if (!request.mode_instance) request.mode_instance = mode_instance();
    const auto ack = host_.queue().enqueue(std::move(request));
    if (ack.refused()) return ack;
    if (accepted) accepted(ack);
    if (live_) {
        live_->wake_controls();
        return ack;
    }
    const auto replies = poll();
    if (reconcile_ && !replies.empty()) reconcile_(replies);
    for (const auto& reply : replies)
        if (reply.id == ack.id) return reply;
    return {ack.id, AckStage::Refused, AdmissionRefusal::Cancelled};
}

std::vector<AdmissionAck> RunningGame::poll() const {
    std::vector<AdmissionAck> replies;
    if (!*this) return replies;
    if (session_) {
        const auto summary = host_.queue().drain_on_owner(*session_, host_.session_generation, mode_instance());
        if (summary.gate_hold_update) host_.active_gate_hold = *summary.gate_hold_update;
        if (summary.single_step_requested) host_.single_step_pending = true;
    }
    host_.queue().take_replies(replies);
    return replies;
}

void RunningGame::step(SimGateInput gate, const std::function<void(const SimTickPlan&)>& advance,
                       const std::function<void()>& present) const {
    gate.session = static_cast<bool>(*this);
    if (live_) {
        live_->set_gate_hold(live_->in_battle() && sim_tick_plan(gate).hold != SimHold::None);
        present();
        return;
    }
    if (session_) {
        const auto replies = poll();
        if (reconcile_ && !replies.empty()) reconcile_(replies);
    }
    const auto plan = sim_tick_plan(gate);
    if (session_ && plan.hold != host_.active_gate_hold)
        control({ControlOpKind::SetGateHold, false, plan.hold});
    advance(plan);
}

bool RunningGame::load(const std::string& path, const std::function<bool()>& load_inline,
                       const CampaignLoader& load_campaign, std::string& error) const {
    if (load_campaign && !path.empty()) {
        uint64_t tick = 0;
        std::string description;
        SaveMeta meta;
        if (read_save_header(path, tick, description) && decode_description(description, meta) && meta.kind == "campaign")
            return load_campaign(meta.campaign);
        std::printf("sim_thread: session=inline fallback_reason=load_not_a_campaign_save\n");
    }
    SimOwnerPark park(live_ ? live_->owner() : nullptr);
    if (!park.ok()) {
        error = "timed out waiting to park the running simulation";
        return false;
    }
    if (!load_inline()) return false;
    park.release();
    return true;
}

GameSaveResult RunningGame::save(SaveCheckpointRequest request) const {
    GameSaveResult result;
    if (session_) {
        result.tick = session_->host().frame();
        if (save_game(*session_, request.dir, request.name, request.title, request.saved_at, &result.path, &result.error))
            result.status = SaveStatus::Saved;
        else if (!session_->check_save().empty())
            result.status = SaveStatus::Refused;
    } else if (live_ && live_->request_save(std::move(request))) {
        result.status = SaveStatus::Pending;
    } else {
        result.status = SaveStatus::Refused;
        result.error = live_ ? "a save is already in progress" : "no game is running";
    }
    return result;
}

std::optional<SaveCheckpointResult> RunningGame::poll_save() const {
    return live_ ? live_->poll_save_checkpoint() : std::nullopt;
}

GameSaveResult RunningGame::finish_save(SaveCheckpointResult& cp, const GamePresentationSaveData& presentation,
                                        const std::string& directory, const std::string& name) const {
    GameSaveResult result;
    result.tick = cp.save_tick;
    if (cp.refused) result.status = SaveStatus::Refused;
    result.error = cp.err;
    if (!live_ || cp.cancelled || cp.session_generation != host_.session_generation) {
        result.status = SaveStatus::Refused;
        result.error = "save belongs to a retired session";
    } else if (cp.ok && write_checkpoint_file(cp, presentation, directory, name, &result.path, &result.error)) {
        result.status = SaveStatus::Saved;
        if (cp.has_pending_crc) (void)live_->commit_saved_crc(cp.pending_crc, cp.session_generation);
    }
    return result;
}

QuitResult RunningGame::quit_skirmish() const {
    if (session_ && session_->spec().kind == SessionKind::Skirmish) return QuitResult::ShowResults;
    if (live_ && live_->spec().kind == SessionKind::Skirmish && live_->quit_skirmish()) return QuitResult::Pending;
    return QuitResult::Unavailable;
}

}  // namespace alamo::game
