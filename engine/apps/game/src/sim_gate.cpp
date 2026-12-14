// #806 the sim-tick gate and the retreat routing (sim_gate.hpp).
#include "alamo/game/sim_gate.hpp"

namespace alamo::game {

const char* sim_hold_name(SimHold h) {
    switch (h) {
        case SimHold::None: return "none";
        case SimHold::NoSession: return "no session";
        case SimHold::ProbeHold: return "probe hold";
        case SimHold::ScriptHold: return "script hold";
        case SimHold::Paused: return "paused";
        case SimHold::BattleEnd: return "battle end";
        case SimHold::StorySummary: return "story summary";
        case SimHold::Movie: return "movie";
        case SimHold::BattleZoom: return "battle zoom";
        case SimHold::LoadIntro: return "load intro";
        case SimHold::Screen: return "screen";
        case SimHold::AttractIdle: return "attract idle";
    }
    return "?";
}

SimTickPlan sim_tick_plan(const SimGateInput& in) {
    using S = SimGateInput::Screen;
    auto hold = [](SimHold h) { return SimTickPlan{h, SimSchedule::Hold, 0}; };
    if (!in.session) return hold(SimHold::NoSession);
    if (in.probe_hold) return hold(SimHold::ProbeHold);
    if (in.script_hold) return hold(SimHold::ScriptHold);
    if (in.paused) return hold(SimHold::Paused);
    if (in.battle_end_open) return hold(SimHold::BattleEnd);
    if (in.story_summary_open) return hold(SimHold::StorySummary);
    if (in.movie_pauses_game) return hold(SimHold::Movie);
    if (in.battle_zoom) return hold(SimHold::BattleZoom);
    if (in.load_intro) return hold(SimHold::LoadIntro);
    const bool demo = in.screen == S::Menu && in.demo_session;
    if ((in.screen == S::Menu && !demo) || in.screen == S::BattleLoad || in.screen == S::Quit) return hold(SimHold::Screen);
    if (demo && in.attract_idle) return hold(SimHold::AttractIdle);
    if (demo && !in.battle_view_active) {
        // A failed view must wait for the menu's next map cycle. Fast-running
        // an already pushed battle retries its map upload up to 200 times per frame.
        if (in.demo_in_battle) return hold(SimHold::Screen);
        return {SimHold::None, SimSchedule::FastRun, kFastRunTicks};
    }
    if (in.screen == S::SessionLoad) return {SimHold::None, SimSchedule::FastRun, kFastRunTicks};
    if (in.benchmark) return {SimHold::None, SimSchedule::Benchmark, 0};
    if (in.smoke) return {SimHold::None, SimSchedule::Smoke, in.screen == S::Galactic ? 16 : 4};
    return {SimHold::None, SimSchedule::Realtime, 0};
}

bool sim_keeps_ticking(const SimTickPlan& plan, const SimGateInput& start, const SimGateInput& now) {
    if (plan.schedule != SimSchedule::FastRun && plan.schedule != SimSchedule::Smoke) return false;
    if (plan.schedule == SimSchedule::FastRun && start.screen == SimGateInput::Screen::Menu)  // the attract demo
        return now.demo_session && !now.demo_in_battle && !now.battle_view_active;
    return now.session && now.screen == start.screen;
}

RetreatRoute route_retreat(const RetreatState& s) {
    if (s.cancellable) return RetreatRoute::Cancel;
    if (!s.own_retreat_running && s.refusal != 0) return RetreatRoute::Refuse;
    return s.dialog_open ? RetreatRoute::Submit : RetreatRoute::Confirm;
}

}  // namespace alamo::game
