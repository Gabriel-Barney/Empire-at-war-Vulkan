// alamo_game_sim_gate_tests (#806, data-free): alamo_game's sim-tick gate and retreat routing (sim_gate.hpp).
//   * one check per hold reason: that reason alone holds the sim, and it wins over every reason after it;
//   * the schedules once nothing holds: the attract demo's and the session load's fast run, the benchmark, the smoke's
//     fixed counts, the wall clock; when a fast run / smoke frame stops early;
//   * the Retreat routing: cancel, refuse, confirm (the dialog), and the command as it is with the dialog open.
#include <cstdio>
#include <string_view>

#include "alamo/game/sim_gate.hpp"
#include "alamo/test/support.hpp"

using ::alamo::test::g_fail;
namespace game = alamo::game;
using game::SimHold;
using game::SimSchedule;
using Screen = game::SimGateInput::Screen;

namespace {

// A battle in a running game: nothing holds, the sim ticks on the wall clock.
game::SimGateInput running() {
    game::SimGateInput in;
    in.screen = Screen::Battle;
    in.session = true;
    return in;
}

void holds() {
    CHECK(game::sim_tick_plan(running()).hold == SimHold::None && game::sim_tick_plan(running()).schedule == SimSchedule::Realtime);
    struct Case {
        SimHold want;
        void (*set)(game::SimGateInput&);
    };
    // in the gate's order: each case also has every later reason set, which it must win over
    const Case cases[] = {
        {SimHold::NoSession, [](game::SimGateInput& i) { i.session = false; }},
        {SimHold::ProbeHold, [](game::SimGateInput& i) { i.probe_hold = true; }},
        {SimHold::ScriptHold, [](game::SimGateInput& i) { i.script_hold = true; }},
        {SimHold::Paused, [](game::SimGateInput& i) { i.paused = true; }},
        {SimHold::BattleEnd, [](game::SimGateInput& i) { i.battle_end_open = true; }},
        {SimHold::StorySummary, [](game::SimGateInput& i) { i.story_summary_open = true; }},
        {SimHold::Movie, [](game::SimGateInput& i) { i.movie_pauses_game = true; }},
        {SimHold::BattleZoom, [](game::SimGateInput& i) { i.battle_zoom = true; }},  // #1250
        {SimHold::LoadIntro, [](game::SimGateInput& i) { i.load_intro = true; }},
        {SimHold::Screen, [](game::SimGateInput& i) { i.screen = Screen::BattleLoad; }},
    };
    const size_t n = sizeof(cases) / sizeof(cases[0]);
    for (size_t k = 0; k < n; ++k) {
        game::SimGateInput alone = running();
        cases[k].set(alone);
        const game::SimTickPlan p = game::sim_tick_plan(alone);
        CHECK(p.hold == cases[k].want && p.schedule == SimSchedule::Hold && p.max_ticks == 0);
        game::SimGateInput all = running();
        for (size_t j = k; j < n; ++j) cases[j].set(all);
        CHECK(game::sim_tick_plan(all).hold == cases[k].want);
    }
    // the screens that hold: the main menu without the demo, the battle load screen, quitting; the others tick
    for (const Screen s : {Screen::Menu, Screen::BattleLoad, Screen::Quit}) {
        game::SimGateInput in = running();
        in.screen = s;
        CHECK(game::sim_tick_plan(in).hold == SimHold::Screen);
    }
    for (const Screen s : {Screen::Galactic, Screen::Battle, Screen::Movie, Screen::SessionLoad}) {
        game::SimGateInput in = running();
        in.screen = s;
        CHECK(game::sim_tick_plan(in).hold == SimHold::None);
    }
    // the attract demo behind the main menu ticks, except in its idle pause
    game::SimGateInput demo = running();
    demo.screen = Screen::Menu;
    demo.demo_session = true;
    CHECK(game::sim_tick_plan(demo).hold == SimHold::None);
    demo.attract_idle = true;
    CHECK(game::sim_tick_plan(demo).hold == SimHold::AttractIdle);
    demo.paused = true;  // an earlier reason wins
    CHECK(game::sim_tick_plan(demo).hold == SimHold::Paused);
    // the idle flag outside the demo does nothing
    game::SimGateInput idle = running();
    idle.attract_idle = true;
    CHECK(game::sim_tick_plan(idle).hold == SimHold::None);
    CHECK(std::string_view(game::sim_hold_name(SimHold::Paused)) == "paused");
}

void schedules() {
    // the demo's hidden galaxy runs fast until its battle view is up, then on the wall clock
    game::SimGateInput demo = running();
    demo.screen = Screen::Menu;
    demo.demo_session = true;
    game::SimTickPlan p = game::sim_tick_plan(demo);
    CHECK(p.schedule == SimSchedule::FastRun && p.max_ticks == 200);
    demo.battle_view_active = true;
    CHECK(game::sim_tick_plan(demo).schedule == SimSchedule::Realtime);
    // a skirmish's hidden galaxy on the session load screen: fast, even in a smoke or a benchmark
    game::SimGateInput load = running();
    load.screen = Screen::SessionLoad;
    load.smoke = load.benchmark = true;
    p = game::sim_tick_plan(load);
    CHECK(p.schedule == SimSchedule::FastRun && p.max_ticks == 200);
    // the benchmark's own schedule wins over the smoke's
    game::SimGateInput bench = running();
    bench.benchmark = bench.smoke = true;
    CHECK(game::sim_tick_plan(bench).schedule == SimSchedule::Benchmark && game::sim_tick_plan(bench).max_ticks == 0);
    // --smoke: 16 ticks a frame on the galactic map, 4 in a battle
    game::SimGateInput smoke = running();
    smoke.smoke = true;
    p = game::sim_tick_plan(smoke);
    CHECK(p.schedule == SimSchedule::Smoke && p.max_ticks == 4);
    smoke.screen = Screen::Galactic;
    p = game::sim_tick_plan(smoke);
    CHECK(p.schedule == SimSchedule::Smoke && p.max_ticks == 16);
    CHECK(game::sim_tick_plan(running()).max_ticks == 0);

    // a frame's ticks stop at a screen change (smoke, session load) or once the demo's battle is up
    game::SimGateInput now = smoke;
    CHECK(game::sim_keeps_ticking(p, smoke, now));
    now.screen = Screen::BattleLoad;  // a battle start ends the frame's ticks
    CHECK(!game::sim_keeps_ticking(p, smoke, now));
    now = smoke;
    now.session = false;
    CHECK(!game::sim_keeps_ticking(p, smoke, now));
    const game::SimTickPlan lp = game::sim_tick_plan(load);
    now = load;
    CHECK(game::sim_keeps_ticking(lp, load, now));
    now.screen = Screen::Battle;
    CHECK(!game::sim_keeps_ticking(lp, load, now));
    demo.battle_view_active = false;
    const game::SimTickPlan dp = game::sim_tick_plan(demo);
    now = demo;
    CHECK(game::sim_keeps_ticking(dp, demo, now));
    now.battle_view_active = true;
    CHECK(!game::sim_keeps_ticking(dp, demo, now));
    // #1608: a failed map upload leaves no view, but the hidden galaxy
    // already pushed its battle. Do not start it again on every tick.
    now = demo;
    now.demo_in_battle = true;
    CHECK(!game::sim_keeps_ticking(dp, demo, now));
    CHECK(game::sim_tick_plan(now).schedule == SimSchedule::Hold);
    now.battle_view_active = true;
    CHECK(game::sim_tick_plan(now).schedule == SimSchedule::Realtime);
    now = demo;
    now.demo_session = false;
    CHECK(!game::sim_keeps_ticking(dp, demo, now));
    // one-step schedules never continue
    CHECK(!game::sim_keeps_ticking(game::sim_tick_plan(running()), running(), running()));
    CHECK(!game::sim_keeps_ticking(game::sim_tick_plan(bench), bench, bench));
}

void retreat() {
    using game::RetreatRoute;
    game::RetreatState s;
    CHECK(game::route_retreat(s) == RetreatRoute::Confirm);  // allowed, no dialog: ask first
    s.dialog_open = true;
    CHECK(game::route_retreat(s) == RetreatRoute::Submit);  // the dialog is up: the command goes on
    s = {};
    s.refusal = 3;
    CHECK(game::route_retreat(s) == RetreatRoute::Refuse);  // a refusal plays the line, opens nothing
    s.dialog_open = true;
    CHECK(game::route_retreat(s) == RetreatRoute::Refuse);
    s = {};
    s.cancellable = true;
    s.own_retreat_running = true;
    CHECK(game::route_retreat(s) == RetreatRoute::Cancel);  // the second click cancels the running retreat
    s.refusal = 3;
    s.dialog_open = true;
    CHECK(game::route_retreat(s) == RetreatRoute::Cancel);  // cancel wins over everything
    s = {};
    s.own_retreat_running = true;  // past its countdown: no refusal line
    s.refusal = 3;
    CHECK(game::route_retreat(s) == RetreatRoute::Confirm);
}

// #1915 (06): scripted-clock poller servicing controls during pause, clearing resume hold BEFORE its command drains,
// advancing at most one tick per poll, single-step while paused, timer fallback, and cinematic/menu holds.
void scripted_clock_and_controls_1915() {
    game::SimGatePoller poller(33, 33);
    const game::SimGateInput base = running();
    uint64_t sim_tick = 0;
    bool sim_paused = false;
    bool resume_cmd_pending = false;
    bool resume_cmd_drained_while_unpaused = false;
    bool pending_pause = false;
    bool pending_resume = false;
    bool pending_single_step = false;
    bool fast_forward = false;
    bool pending_ff = false;

    auto service = [&]() -> game::SimGatePoller::ControlPollState {
        game::SimGatePoller::ControlPollState cs;
        cs.paused = sim_paused;
        if (pending_ff) {
            pending_ff = false;
            fast_forward = !fast_forward;
            ++cs.serviced;
        }
        if (pending_pause) {
            pending_pause = false;
            sim_paused = true;
            cs.paused = true;
            ++cs.serviced;
        }
        if (pending_resume) {
            pending_resume = false;
            // Clear the resume hold BEFORE its Resume command drains on the tick.
            sim_paused = false;
            cs.paused = false;
            cs.resume_cleared = true;
            resume_cmd_pending = true;
            ++cs.serviced;
        }
        if (pending_single_step) {
            pending_single_step = false;
            cs.single_step = true;
            ++cs.serviced;
        }
        return cs;
    };
    auto step_one = [&](uint64_t& after) -> bool {
        if (resume_cmd_pending) {
            CHECK(!sim_paused);  // resume hold MUST already be cleared before the command drains
            resume_cmd_pending = false;
            resume_cmd_drained_while_unpaused = true;
        }
        ++sim_tick;
        after = sim_tick;
        return true;
    };

    // 1. First poll advances 1 tick; huge clock jump (+500 ms) still advances AT MOST ONE tick per poll.
    auto r = poller.poll(0, base, service, step_one);
    CHECK(r.ticked && r.tick_after == 1 && sim_tick == 1);
    r = poller.poll(10, base, service, step_one);  // < 33 ms: no tick
    CHECK(!r.ticked && sim_tick == 1);
    r = poller.poll(500, base, service, step_one);  // +490 ms: AT MOST ONE tick per poll
    CHECK(r.ticked && r.tick_after == 2 && sim_tick == 2);

    // 2. Pause + service controls during pause (fast forward toggled while paused; no tick advances).
    pending_pause = true;
    r = poller.poll(600, base, service, step_one);
    CHECK(r.controls_serviced == 1 && r.hold == SimHold::Paused && !r.ticked && sim_tick == 2);
    pending_ff = true;
    r = poller.poll(700, base, service, step_one);
    CHECK(r.controls_serviced == 1 && fast_forward && r.hold == SimHold::Paused && !r.ticked && sim_tick == 2);

    // 3. Single-step while paused advances exactly 1 tick and remains paused.
    pending_single_step = true;
    r = poller.poll(750, base, service, step_one);
    CHECK(r.controls_serviced == 1 && r.ticked && r.single_stepped && r.tick_after == 3 && sim_tick == 3 && poller.paused());
    r = poller.poll(800, base, service, step_one);
    CHECK(!r.ticked && r.hold == SimHold::Paused && sim_tick == 3);

    // 4. Resume clears resume hold BEFORE its Resume command drains on the tick.
    pending_resume = true;
    r = poller.poll(850, base, service, step_one);
    CHECK(r.controls_serviced == 1 && r.resume_hold_cleared && r.ticked && r.tick_after == 4);
    CHECK(resume_cmd_drained_while_unpaused && !poller.paused());

    // 5. Menu hold and cinematic hold block ticking while STILL servicing controls.
    poller.set_menu_hold(true);
    pending_ff = true;
    r = poller.poll(950, base, service, step_one);
    CHECK(r.controls_serviced == 1 && !fast_forward && r.hold == SimHold::Paused && !r.ticked && sim_tick == 4);
    poller.set_menu_hold(false);
    poller.set_cinematic_hold(true);
    pending_ff = true;
    r = poller.poll(1050, base, service, step_one);
    CHECK(r.controls_serviced == 1 && fast_forward && r.hold == SimHold::Movie && !r.ticked && sim_tick == 4);
    poller.set_cinematic_hold(false);

    // 6. Timer fallback when clock stalls (now_ms stops advancing): bounded 1 tick per poll using fallback period.
    poller.set_timer_fallback(true, 33);
    r = poller.poll(1100, base, service, step_one);
    CHECK(r.ticked && sim_tick == 5);
    r = poller.poll(1100, base, service, step_one);  // stalled clock -> timer fallback fires
    CHECK(r.ticked && r.used_timer_fallback && sim_tick == 6);
}

}  // namespace

int main() {
    holds();
    schedules();
    retreat();
    scripted_clock_and_controls_1915();  // #1915 (06)
    return ::alamo::test::report("alamo_game_sim_gate_tests");
}
