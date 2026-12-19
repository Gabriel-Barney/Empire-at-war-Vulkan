// The host's dedicated-play paths (--sim-thread dedicated: session_ null, session_ui_.live_sim set): the inline
// session's state read through the live session host or the owner's published snapshots instead (#2032).
#include "game_app.hpp"

#include <cinttypes>
#include <cstdio>

namespace alamo_game_app {

const SessionSpec* App::active_spec() const {
    if (session_) return &session_->spec();
    if (const auto* live = game::live_session_host_ptr(session_ui_.live_sim)) return &live->spec();
    return nullptr;
}

bool App::pause_requested_now() const {
    if (session_) return session_->pause_requested();
    return game::live_session_host_ptr(session_ui_.live_sim) && session_ui_.live_story.state.pause_requested;
}

bool App::fast_forward_now() const {
    if (session_) return session_->fast_forward();
    return game::live_session_host_ptr(session_ui_.live_sim) && session_ui_.live_story.state.fast_forward;
}

void App::close_special_dialog() {
    if (session_) {
        session_->close_special_dialog();
        capture_galactic_view();
        return;
    }
    if (game::live_session_host_ptr(session_ui_.live_sim))
        (void)submit_control({game::ControlOpKind::CloseSpecialDialog, false, game::SimHold::None});
}

void App::set_presentation_rate_lock(bool on) {
    if (session_) session_->set_presentation_rate_lock(on);
    else if (game::live_session_host_ptr(session_ui_.live_sim))
        (void)submit_control({game::ControlOpKind::SetPresentationRateLock, on, game::SimHold::None});
}

void App::toggle_pause() {
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if (!session_ && !live) return;
    const bool want = !pause_requested_now();
    const game::ControlOpKind op = want ? game::ControlOpKind::Pause : game::ControlOpKind::Resume;
    if (!admitted(submit_control({op, want, game::SimHold::None}))) return;
    controls_.hotkeys.set_paused(want);
    if (session_) {
        std::printf("pause: %s at tick %" PRIu64 "\n", want ? "requested" : "resumed", session_->host().frame());
        return;
    }
    // #2034: until the owner's state comes back, a second press this frame toggles from the request just sent
    session_ui_.live_story.state.pause_requested = want;
    std::printf("pause: %s (dedicated, published tick %" PRIu64 ")\n", want ? "requested" : "resumed",
                session_ui_.live_story.state.host_frame);
}

void App::toggle_fleet_cohesion() {
    if (!bview_.space()) return;
    if (!session_) {
        // #2043: the dedicated owner started from the option (DedicatedSkirmishConfig / DedicatedCampaignConfig
        // fleet_cohesion) and only this toggle changes it, so the option is its state.
        if (!game::live_session_host_ptr(session_ui_.live_sim)) return;
        const bool want = !menu_.options.camera.fleet_cohesion;
        if (submit_control({game::ControlOpKind::SetFleetCohesion, want, game::SimHold::None}).refused()) return;
        menu_.options.camera.fleet_cohesion = want;
        save_game_options();
        return;
    }
    submit_control({game::ControlOpKind::SetFleetCohesion, !session_->fleet_cohesion(), game::SimHold::None});
    if (menu_.options.camera.fleet_cohesion == session_->fleet_cohesion()) return;
    menu_.options.camera.fleet_cohesion = session_->fleet_cohesion();
    save_game_options();
}

}  // namespace alamo_game_app
