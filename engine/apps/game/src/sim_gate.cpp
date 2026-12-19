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

bool dedicated_campaign_runs(SimGateInput in, bool load_screen_open) {
    in.session = true;
    return in.screen == SimGateInput::Screen::Galactic && !load_screen_open && sim_tick_plan(in).hold == SimHold::None;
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

SimGatePoller::SimGatePoller(uint32_t period_ms, uint32_t fallback_period_ms)
    : period_ms_(period_ms > 0 ? period_ms : 1u),
      fallback_period_ms_(fallback_period_ms > 0 ? fallback_period_ms : 1u) {}

void SimGatePoller::reset(uint32_t period_ms) {
    period_ms_ = period_ms > 0 ? period_ms : 1u;
    paused_ = false;
    cinematic_hold_ = false;
    menu_hold_ = false;
    have_last_tick_ms_ = false;
    last_tick_ms_ = 0;
    have_last_poll_ms_ = false;
    last_poll_ms_ = 0;
    fallback_accum_ms_ = 0;
    tick_count_ = 0;
}

void SimGatePoller::set_period_ms(uint32_t period_ms) { period_ms_ = period_ms > 0 ? period_ms : 1u; }

void SimGatePoller::set_timer_fallback(bool enabled, uint32_t fallback_period_ms) {
    timer_fallback_ = enabled;
    fallback_period_ms_ = fallback_period_ms > 0 ? fallback_period_ms : 1u;
}

SimHold SimGatePoller::active_hold(const SimGateInput& in) const {
    SimGateInput eff = in;
    if (menu_hold_) eff.paused = true;
    if (cinematic_hold_) eff.movie_pauses_game = true;
    return sim_tick_plan(eff).hold;
}

SimPollResult SimGatePoller::poll(uint32_t now_ms, const SimGateInput& base_input,
                                  const std::function<ControlPollState()>& service_controls,
                                  const std::function<bool(uint64_t& tick_after)>& run_one_tick) {
    SimPollResult out;
    out.tick_after = tick_count_;

    // 1. Always service ordered controls first — even while paused, in a menu, or in a cinematic hold.
    // A Resume control clears the pause hold BEFORE its Resume command drains on the tick below.
    ControlPollState cs;
    cs.paused = paused_;
    if (service_controls) {
        cs = service_controls();
        out.controls_serviced = cs.serviced;
        out.resume_hold_cleared = cs.resume_cleared;
        paused_ = cs.paused;
    }

    // 2. Evaluate gate holds (base input + menu/cinematic holds + optional control gate override).
    SimGateInput eff = base_input;
    if (menu_hold_) eff.paused = true;
    if (cinematic_hold_) eff.movie_pauses_game = true;
    SimTickPlan plan = sim_tick_plan(eff);
    SimHold hold = plan.hold;
    if (cs.gate_override && *cs.gate_override != SimHold::None && hold == SimHold::None) hold = *cs.gate_override;

    // 3. Single-step while paused (only if no external menu/cinematic/gate hold blocks it).
    if (hold == SimHold::None && paused_) {
        if (cs.single_step && run_one_tick) {
            uint64_t after = tick_count_;
            if (run_one_tick(after)) {
                tick_count_ = after;
                out.ticked = true;
                out.single_stepped = true;
                out.tick_after = tick_count_;
                have_last_tick_ms_ = true;
                last_tick_ms_ = now_ms;
                fallback_accum_ms_ = 0;
            }
            out.hold = SimHold::None;
            return out;
        }
        out.hold = SimHold::Paused;
        return out;
    }

    if (hold != SimHold::None || plan.schedule == SimSchedule::Hold) {
        out.hold = hold != SimHold::None ? hold : SimHold::Screen;
        have_last_poll_ms_ = true;
        last_poll_ms_ = now_ms;
        return out;
    }

    // 4. Decide whether one tick is due under scripted clock or timer fallback (AT MOST ONE tick per poll).
    bool due = false;
    const bool clock_stalled = have_last_poll_ms_ && now_ms <= last_poll_ms_;
    if (!have_last_tick_ms_) {
        due = true;
        if (timer_fallback_ && clock_stalled) out.used_timer_fallback = true;
    } else if (now_ms >= last_tick_ms_ && (now_ms - last_tick_ms_) >= period_ms_) {
        due = true;
    } else if (timer_fallback_ && clock_stalled) {
        fallback_accum_ms_ += fallback_period_ms_;
        if (fallback_accum_ms_ >= period_ms_) {
            fallback_accum_ms_ -= period_ms_;
            due = true;
            out.used_timer_fallback = true;
        }
    }
    have_last_poll_ms_ = true;
    last_poll_ms_ = now_ms;

    if (!due || !run_one_tick) return out;

    uint64_t after = tick_count_;
    if (run_one_tick(after)) {
        tick_count_ = after;
        out.ticked = true;
        out.tick_after = tick_count_;
        have_last_tick_ms_ = true;
        last_tick_ms_ = now_ms;
    }
    return out;
}

}  // namespace alamo::game
