// The host's dedicated-play paths (--sim-thread dedicated: session_ null, session_ui_.live_sim set): the inline
// session's state read through the live session host or the owner's published snapshots instead (#2032).
#include "game_app.hpp"

namespace alamo_game_app {

const SessionSpec* App::active_spec() const {
    if (session_) return &session_->spec();
    if (const auto* live = game::live_session_host_ptr(session_ui_.live_sim)) return &live->spec();
    return nullptr;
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
