#include "alamo/game/session_swap.hpp"

#include <utility>

#include "alamo/game/game_session.hpp"
#include "alamo/game/media_gate.hpp"
#include "alamo/sim/sim_host.hpp"

namespace alamo::game {

struct SessionSaveCoordinator::State {
    mutable std::mutex mu;
    uint64_t seq = 0;
    uint64_t generation_epoch = 0;
    uint64_t active_session_gen = 0;
    uint64_t high_water_session_gen = 0;

    // #1928 (14a): async save eligibility probe state.
    uint64_t active_elig_req_id = 0;
    uint64_t active_elig_gen = 0;
    uint64_t active_elig_mode = 0;
    uint64_t active_dialog_instance = 0;
    bool elig_pending = false;
    std::optional<SaveEligibilityResult> elig_ready;

    // #1929 (14b): async save checkpoint capture state.
    uint64_t active_cp_req_id = 0;
    bool cp_pending = false;
    std::optional<SaveCheckpointResult> cp_ready;
};

SessionSaveCoordinator::SessionSaveCoordinator() : state_(std::make_shared<State>()) {}

SessionSaveCoordinator::~SessionSaveCoordinator() {
    std::lock_guard<std::mutex> lk(state_->mu);
    ++state_->seq;
    state_->active_elig_req_id = state_->seq;
    state_->active_dialog_instance = 0;
    state_->elig_pending = false;
    state_->elig_ready.reset();
    state_->active_cp_req_id = state_->seq;
    state_->cp_pending = false;
    state_->cp_ready.reset();
}

bool SessionSaveCoordinator::begin_eligibility_probe(SimOwner& owner, uint64_t session_generation,
                                                     uint64_t mode_instance, uint64_t dialog_instance) {
    uint64_t req_id = 0;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->elig_pending && state_->active_elig_gen == session_generation &&
            state_->active_elig_mode == mode_instance && state_->active_dialog_instance == dialog_instance) {
            return true;
        }
        req_id = ++state_->seq;
        if (session_generation != 0) {
            state_->active_session_gen = session_generation;
            if (session_generation > state_->high_water_session_gen) state_->high_water_session_gen = session_generation;
        }
        state_->active_elig_req_id = req_id;
        state_->active_elig_gen = session_generation;
        state_->active_elig_mode = mode_instance;
        state_->active_dialog_instance = dialog_instance;
        state_->elig_pending = true;
        state_->elig_ready.reset();
    }

    std::shared_ptr<State> st = state_;
    auto op = [st, req_id, session_generation, mode_instance, dialog_instance](GameSession& session) {
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (!st->elig_pending || st->active_elig_req_id != req_id) return;
        }
        // Sync any in-flight tactical AI lane without advancing lane_collect, then check eligibility.
        // GameSession::check_save() performs no file writes and adds no CRC records.
        session.sync_ai_lane();
        const uint64_t live_mode = session.active_mode_instance();
        const uint64_t frame = session.host().frame();
        const std::string why = session.check_save();

        SaveEligibilityResult res;
        res.request_id = req_id;
        res.session_generation = session_generation;
        res.mode_instance = live_mode != 0 ? live_mode : mode_instance;
        res.dialog_instance = dialog_instance;
        res.sim_frame = frame;
        res.allowed = why.empty();
        res.blocker_reason = why;
        res.cancelled = false;
        res.reused_cache = false;

        std::lock_guard<std::mutex> lk(st->mu);
        if (!st->elig_pending || st->active_elig_req_id != req_id) return;
        st->elig_pending = false;
        st->elig_ready = std::move(res);
    };

    auto on_cancel = [st, req_id, session_generation, mode_instance, dialog_instance]() {
        std::lock_guard<std::mutex> lk(st->mu);
        if (!st->elig_pending || st->active_elig_req_id != req_id) return;
        st->elig_pending = false;
        SaveEligibilityResult res;
        res.request_id = req_id;
        res.session_generation = session_generation;
        res.mode_instance = mode_instance;
        res.dialog_instance = dialog_instance;
        res.allowed = false;
        res.cancelled = true;
        st->elig_ready = std::move(res);
    };

    if (!owner.enqueue_session_op(std::move(op), std::move(on_cancel))) {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->active_elig_req_id == req_id) {
            state_->elig_pending = false;
        }
        return false;
    }
    return true;
}

void SessionSaveCoordinator::cancel_eligibility_probe(uint64_t dialog_instance) {
    std::lock_guard<std::mutex> lk(state_->mu);
    if (dialog_instance != 0 && dialog_instance != state_->active_dialog_instance) return;
    ++state_->seq;
    state_->active_elig_req_id = state_->seq;
    state_->active_dialog_instance = 0;
    state_->elig_pending = false;
    state_->elig_ready.reset();
}

std::optional<SaveEligibilityResult> SessionSaveCoordinator::poll_eligibility() {
    std::lock_guard<std::mutex> lk(state_->mu);
    if (!state_->elig_ready) return std::nullopt;
    std::optional<SaveEligibilityResult> out = std::move(state_->elig_ready);
    state_->elig_ready.reset();
    return out;
}

bool SessionSaveCoordinator::eligibility_pending() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->elig_pending;
}

bool SessionSaveCoordinator::request_save_checkpoint(SimOwner& owner, SaveCheckpointRequest req) {
    uint64_t req_id = 0;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->cp_pending) return false;
        req_id = req.request_id != 0 ? req.request_id : ++state_->seq;
        if (req_id > state_->seq) state_->seq = req_id;
        req.request_id = req_id;
        if (req.session_generation != 0) state_->active_session_gen = req.session_generation;
        state_->active_cp_req_id = req_id;
        state_->cp_pending = true;
        state_->cp_ready.reset();
    }

    std::shared_ptr<State> st = state_;
    const uint64_t gen = req.session_generation;
    const uint64_t mode = req.mode_instance;
    auto op = [st, req_id, req = std::move(req)](GameSession& session) mutable {
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (!st->cp_pending || st->active_cp_req_id != req_id) return;
        }
        SaveCheckpointResult res = capture_save_checkpoint(session, req);
        std::lock_guard<std::mutex> lk(st->mu);
        if (!st->cp_pending || st->active_cp_req_id != req_id) return;
        st->cp_pending = false;
        st->cp_ready = std::move(res);
    };

    auto on_cancel = [st, req_id, gen, mode]() {
        std::lock_guard<std::mutex> lk(st->mu);
        if (!st->cp_pending || st->active_cp_req_id != req_id) return;
        st->cp_pending = false;
        SaveCheckpointResult res;
        res.request_id = req_id;
        res.session_generation = gen;
        res.mode_instance = mode;
        res.ok = false;
        res.refused = false;
        res.cancelled = true;
        st->cp_ready = std::move(res);
    };

    if (!owner.enqueue_session_op(std::move(op), std::move(on_cancel))) {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->active_cp_req_id == req_id) {
            state_->cp_pending = false;
        }
        return false;
    }
    return true;
}

std::optional<SaveCheckpointResult> SessionSaveCoordinator::poll_save_checkpoint() {
    std::lock_guard<std::mutex> lk(state_->mu);
    if (!state_->cp_ready) return std::nullopt;
    std::optional<SaveCheckpointResult> out = std::move(state_->cp_ready);
    state_->cp_ready.reset();
    return out;
}

bool SessionSaveCoordinator::checkpoint_pending() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->cp_pending;
}

bool SessionSaveCoordinator::commit_saved_crc(SimOwner& owner, uint64_t session_generation, CrcRecord rec) {
    if (rec.systems.empty()) return false;
    uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        // Reject stale commits both while another session is active and after cancel_all() retired the session.
        if (state_->active_session_gen == 0 && state_->high_water_session_gen != 0) return false;
        if (state_->active_session_gen != 0 && session_generation != state_->active_session_gen) return false;
        if (session_generation != 0 && session_generation < state_->high_water_session_gen) return false;
        epoch = state_->generation_epoch;
    }

    std::shared_ptr<State> st = state_;
    auto op = [st, epoch, session_generation, rec = std::move(rec)](GameSession& session) mutable {
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->generation_epoch != epoch) return;
            if (st->active_session_gen == 0 && st->high_water_session_gen != 0) return;
            if (st->active_session_gen != 0 && session_generation != st->active_session_gen) return;
        }
        session.commit_saved_crc(std::move(rec));
    };
    return owner.enqueue_session_op(std::move(op));
}

void SessionSaveCoordinator::cancel_all() {
    std::lock_guard<std::mutex> lk(state_->mu);
    ++state_->seq;
    ++state_->generation_epoch;
    state_->active_session_gen = 0;
    state_->active_elig_req_id = state_->seq;
    state_->active_elig_gen = 0;
    state_->active_elig_mode = 0;
    state_->active_dialog_instance = 0;
    state_->elig_pending = false;
    state_->elig_ready.reset();
    state_->active_cp_req_id = state_->seq;
    state_->cp_pending = false;
    state_->cp_ready.reset();
}

uint64_t SessionSaveCoordinator::active_dialog_instance() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->active_dialog_instance;
}

uint64_t SessionSaveCoordinator::next_request_id() {
    std::lock_guard<std::mutex> lk(state_->mu);
    return ++state_->seq;
}

LoadedSessionSnapshot extract_loaded_session_snapshot(GameSession& session) {
    LoadedSessionSnapshot snap;
    snap.spec = session.spec();
    snap.loaded = session.loaded();
    snap.loaded_with_different_data = session.loaded_with_different_data();
    snap.in_battle = session.in_battle();
    snap.local_player = session.local_player();
    snap.playthrough = session.playthrough();
    snap.playthrough_started = session.playthrough_started();
    snap.pause_requested = session.pause_requested();
    snap.story_running = session.story_running();
    snap.galactic_ai_running = session.galactic_ai_running();
    snap.frame = session.host().frame();
    snap.mode_instance = session.active_mode_instance();
    snap.loaded_presentation = session.take_loaded_presentation();
    snap.loaded_build_tab_space = session.loaded_build_tab_space();
    snap.loaded_overlay = session.take_loaded_overlay();
    return snap;
}

bool restore_replacement_session(std::unique_ptr<SimOwner>& active, SimOwnerConfig candidate_cfg,
                                 SimOwnerHooks candidate_hooks, LoadedSessionSnapshot& out_snap,
                                 bool* out_different_data, std::string* out_err, uint32_t park_timeout_ms) {
    out_snap = {};
    if (out_different_data) *out_different_data = false;
    if (out_err) out_err->clear();

    bool parked_outgoing = false;
    if (active && active->running()) {
        if (!active->park(park_timeout_ms)) {
            if (out_err) *out_err = "timed out waiting to park active simulation owner";
            return false;
        }
        parked_outgoing = true;
    }

    const bool caller_wanted_paused = candidate_cfg.start_paused;
    MediaGateFence* const shared_gate = candidate_cfg.media_gate;
    const bool skip_initial_capture = candidate_cfg.skip_initial_capture;
    // Always keep candidate paused during overlap so tick 1 never runs while the outgoing owner is still alive.
    candidate_cfg.start_paused = true;

    LoadedSessionSnapshot staged_snap;
    auto user_ready = std::move(candidate_hooks.on_session_ready);
    candidate_hooks.on_session_ready = [&staged_snap, user_ready = std::move(user_ready)](
                                           GameSession& session, std::string& ready_err) -> bool {
        if (user_ready && !user_ready(session, ready_err)) return false;
        staged_snap = extract_loaded_session_snapshot(session);
        return true;
    };

    auto candidate = std::make_unique<SimOwner>();
    std::string cand_err;
    if (!candidate->start(std::move(candidate_cfg), std::move(candidate_hooks), &cand_err)) {
        if (out_different_data) *out_different_data = candidate->loaded_different_data();
        if (out_err) *out_err = cand_err.empty() ? candidate->error() : std::move(cand_err);
        candidate->join();
        candidate.reset();
        if (parked_outgoing && active) active->resume_parked();
        return false;
    }

    if (out_different_data) *out_different_data = staged_snap.loaded_with_different_data;
    out_snap = std::move(staged_snap);

    // Join and destroy the outgoing owner strictly BEFORE promoting/unpausing candidate so two sessions
    // never share the job pool during ticks.
    if (active) {
        active->join();
        active.reset();
    }
    // #2046: the outgoing owner's stop cancels the media gate both owners share (SimOwner::request_stop); left set,
    // the candidate's first gate check ends its tick loop before tick 1 (a dedicated load that never ticks).
    if (shared_gate) shared_gate->clear_cancel();
    active = std::move(candidate);
    if (!caller_wanted_paused && !skip_initial_capture) {
        active->begin_run();
    }
    return true;
}

}  // namespace alamo::game
