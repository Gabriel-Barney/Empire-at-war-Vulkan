// alamo_game_sim_gate_tests (#806, data-free): alamo_game's sim-tick gate and retreat routing (sim_gate.hpp).
//   * one check per hold reason: that reason alone holds the sim, and it wins over every reason after it;
//   * the schedules once nothing holds: the attract demo's and the session load's fast run, the benchmark, the smoke's
//     fixed counts, the wall clock; when a fast run / smoke frame stops early;
//   * the Retreat routing: cancel, refuse, confirm (the dialog), and the command as it is with the dialog open.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "alamo/commands/command.hpp"
#include <filesystem>
#include "alamo/core/host_fs.hpp"
#include "alamo/game/campaign_poll.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/live_session_host.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/media_gate.hpp"
#include "alamo/game/sim_gate.hpp"
#include "alamo/game/story_ui.hpp"
#include "alamo/test/runner.hpp"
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

// #1927 (Simulation 13b): PausingMovie gates the next tick until STORY_MOVIE_DONE feedback is supplied AND acked.
void media_gate_pausing_movie_1927() {
    game::SimGatePoller poller(33, 33);
    game::MediaGateFence fence;
    const game::SimGateInput base = running();
    constexpr uint64_t kGen = 1;
    constexpr uint64_t kMode = 1;

    uint64_t sim_tick = 0;
    bool fast_forward = false;
    bool pending_ff = false;
    std::vector<std::string> timeline;
    std::vector<alamo::sim::StoryUiNotification> admitted_notifications;

    auto admit = [&](const game::MediaGateFeedback& fb) {
        alamo::sim::StoryUiNotification n;
        CHECK(game::read_story_ui_event(fb.event, n));
        admitted_notifications.push_back(n);
        timeline.push_back("feedback:" + n.name);
    };
    auto service = [&]() -> game::SimGatePoller::ControlPollState {
        game::SimGatePoller::ControlPollState cs;
        if (pending_ff) {
            pending_ff = false;
            fast_forward = !fast_forward;
            ++cs.serviced;
        }
        return cs;
    };
    auto step_one = [&](uint64_t& after) -> bool {
        ++sim_tick;
        after = sim_tick;
        timeline.push_back("tick:" + std::to_string(sim_tick));
        return true;
    };

    // Baseline tick advances normally before any media gate opens.
    auto r = game::poll_with_media_gate(poller, fence, kGen, kMode, 0, base, admit, service, step_one);
    CHECK(!r.held_by_media_gate && r.poll.ticked && sim_tick == 1);

    // Open PausingMovie gate on tick 1.
    const game::MediaGateOpId movie_op =
        fence.open_gate(game::MediaGateRequest::pausing_movie(kGen, kMode, sim_tick, "Intro_Movie"));
    CHECK(movie_op != game::kNoMediaGateOpId);
    CHECK(fence.has_active_gate(kGen, kMode) && fence.active_gate_count() == 1);
    const auto active = fence.active_gates();
    CHECK(active.size() == 1 && active[0].op_id == movie_op && active[0].kind == game::MediaGateKind::PausingMovie &&
          active[0].requires_feedback && !active[0].feedback_supplied);

    // Attempting to acknowledge without STORY_MOVIE_DONE feedback MUST fail and keep the gate open.
    CHECK(fence.acknowledge(movie_op, kGen, kMode) == game::MediaGateAckStatus::MissingRequiredFeedback);
    CHECK(fence.has_active_gate(kGen, kMode) && fence.stats().rejected_missing_feedback == 1);

    // Controlled clock advances +100 ms: tick stays held (SimHold::Movie), while controls are STILL serviced.
    pending_ff = true;
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 100, base, admit, service, step_one);
    CHECK(r.held_by_media_gate && r.poll.hold == SimHold::Movie && !r.poll.ticked && sim_tick == 1);
    CHECK(r.poll.controls_serviced == 1 && fast_forward);

    // Supply STORY_MOVIE_DONE feedback first; gate still holds until explicit ack.
    CHECK(fence.supply_feedback(movie_op, kGen, kMode, game::make_movie_done_feedback("Intro_Movie")));
    CHECK(fence.has_active_gate(kGen, kMode));
    CHECK(fence.acknowledge(movie_op, kGen, kMode) == game::MediaGateAckStatus::Acknowledged);
    CHECK(!fence.has_active_gate(kGen, kMode) && fence.active_gate_count() == 0);

    // Next poll drains STORY_MOVIE_DONE and admits it BEFORE advancing tick 2.
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 133, base, admit, service, step_one);
    CHECK(!r.held_by_media_gate && r.reserved_feedback_drained == 1 && r.poll.ticked && sim_tick == 2);
    CHECK(admitted_notifications.size() == 1 &&
          admitted_notifications[0].kind == alamo::sim::StoryUiEvent::MovieDone &&
          admitted_notifications[0].name == "Intro_Movie" && !admitted_notifications[0].tactical);
    CHECK(timeline.size() == 3 && timeline[0] == "tick:1" && timeline[1] == "feedback:Intro_Movie" &&
          timeline[2] == "tick:2");
    CHECK(fence.stats().gates_opened == 1 && fence.stats().gates_acknowledged == 1 &&
          fence.stats().feedback_reserved_delivered == 1);
}

// #1927 (Simulation 13b): CinematicRateLock holds until acknowledged, then advances at the locked cinematic period.
void media_gate_cinematic_rate_lock_1927() {
    constexpr uint32_t kFastPeriodMs = 8;
    game::SimGatePoller poller(kFastPeriodMs, kFastPeriodMs);
    game::MediaGateFence fence;
    const game::SimGateInput base = running();
    constexpr uint64_t kGen = 2;
    constexpr uint64_t kMode = 1;
    uint64_t sim_tick = 0;

    auto step_one = [&](uint64_t& after) -> bool {
        ++sim_tick;
        after = sim_tick;
        return true;
    };

    // Fast-forward ticks at 8 ms period before rate lock.
    auto r = game::poll_with_media_gate(poller, fence, kGen, kMode, 0, base, nullptr, nullptr, step_one);
    CHECK(r.poll.ticked && sim_tick == 1);
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 8, base, nullptr, nullptr, step_one);
    CHECK(r.poll.ticked && sim_tick == 2);

    // Open CinematicRateLock activation gate (no gameplay feedback required; ack confirms rate lock applied).
    const game::MediaGateOpId lock_op =
        fence.open_gate(game::MediaGateRequest::cinematic_rate_lock(kGen, kMode, sim_tick, true, "CineLockOn"));
    CHECK(lock_op != game::kNoMediaGateOpId && fence.has_active_gate(kGen, kMode));

    // Held until acknowledged, even across a +50 ms jump.
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 58, base, nullptr, nullptr, step_one);
    CHECK(r.held_by_media_gate && r.poll.hold == SimHold::Movie && !r.poll.ticked && sim_tick == 2);
    CHECK(!fence.cinematic_rate_locked());

    // Acknowledge rate lock -> fence reflects locked state; poller adopts locked 33 ms period.
    CHECK(fence.acknowledge(lock_op, kGen, kMode) == game::MediaGateAckStatus::Acknowledged);
    CHECK(fence.cinematic_rate_locked() && !fence.has_active_gate(kGen, kMode));
    poller.set_period_ms(fence.cinematic_rate_locked() ? game::kCinematicRateLockPeriodMs : kFastPeriodMs);

    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 60, base, nullptr, nullptr, step_one);
    CHECK(!r.held_by_media_gate && r.cinematic_rate_locked && r.poll.ticked && sim_tick == 3);
    // +10 ms would tick under fast period (8 ms), but MUST NOT tick under locked 33 ms cinematic period.
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 70, base, nullptr, nullptr, step_one);
    CHECK(!r.poll.ticked && sim_tick == 3);
    // +33 ms advances cleanly at the locked cinematic period.
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 93, base, nullptr, nullptr, step_one);
    CHECK(r.poll.ticked && sim_tick == 4);

    // Release gate holds until ack, then unlocks back to fast period.
    const game::MediaGateOpId unlock_op =
        fence.open_gate(game::MediaGateRequest::cinematic_rate_lock(kGen, kMode, sim_tick, false, "CineLockOff"));
    CHECK(unlock_op != game::kNoMediaGateOpId);
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 130, base, nullptr, nullptr, step_one);
    CHECK(r.held_by_media_gate && !r.poll.ticked && sim_tick == 4);
    CHECK(fence.acknowledge(unlock_op, kGen, kMode) == game::MediaGateAckStatus::Acknowledged);
    CHECK(!fence.cinematic_rate_locked());
    poller.set_period_ms(fence.cinematic_rate_locked() ? game::kCinematicRateLockPeriodMs : kFastPeriodMs);
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 138, base, nullptr, nullptr, step_one);
    CHECK(r.poll.ticked && sim_tick == 5);
    // +8 ms ticks again immediately under the restored fast period.
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 146, base, nullptr, nullptr, step_one);
    CHECK(r.poll.ticked && sim_tick == 6);
}

// #1927 (Simulation 13b): BlockingSpeech supplies STORY_SPEECH_DONE before ack; multi-gate feedback drains in op-id FIFO.
void media_gate_blocking_speech_1927() {
    game::SimGatePoller poller(33, 33);
    game::MediaGateFence fence;
    const game::SimGateInput base = running();
    constexpr uint64_t kGen = 1;
    constexpr uint64_t kMode = 2;
    uint64_t sim_tick = 0;
    std::vector<game::MediaGateOpId> drained_ids;
    std::vector<alamo::sim::StoryUiNotification> drained_notes;

    auto admit = [&](const game::MediaGateFeedback& fb) {
        drained_ids.push_back(fb.op_id);
        alamo::sim::StoryUiNotification n;
        CHECK(game::read_story_ui_event(fb.event, n));
        drained_notes.push_back(n);
    };
    auto step_one = [&](uint64_t& after) -> bool {
        CHECK(drained_notes.size() == 2);  // both feedbacks MUST be admitted before tick advances
        ++sim_tick;
        after = sim_tick;
        return true;
    };

    const game::MediaGateOpId sp1 =
        fence.open_gate(game::MediaGateRequest::blocking_speech(kGen, kMode, 0, "Speech_First"));
    const game::MediaGateOpId sp2 =
        fence.open_gate(game::MediaGateRequest::blocking_speech(kGen, kMode, 0, "Speech_Second"));
    CHECK(sp1 < sp2 && fence.active_gate_count() == 2 && fence.stats().peak_active_gates == 2);

    // Ack without STORY_SPEECH_DONE is refused and keeps both gates holding.
    CHECK(fence.acknowledge(sp1, kGen, kMode) == game::MediaGateAckStatus::MissingRequiredFeedback);
    auto r = game::poll_with_media_gate(poller, fence, kGen, kMode, 0, base, admit, nullptr, step_one);
    CHECK(r.held_by_media_gate && r.poll.hold == SimHold::Movie && !r.poll.ticked && sim_tick == 0);

    // Complete sp2 while sp1 remains open: sp2 feedback drains, tick stays held until sp1 completes.
    CHECK(fence.supply_feedback_and_ack(sp2, kGen, kMode, game::make_speech_done_feedback("Speech_Second", true)) ==
          game::MediaGateAckStatus::Acknowledged);
    CHECK(fence.has_active_gate(kGen, kMode));
    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 33, base, admit, nullptr, step_one);
    CHECK(r.held_by_media_gate && !r.poll.ticked && sim_tick == 0);
    CHECK(drained_ids.size() == 1 && drained_ids[0] == sp2);

    // Out-of-order completions drained in one batch still deliver in strict ascending op-id FIFO order.
    drained_ids.clear();
    drained_notes.clear();
    const game::MediaGateOpId sp3 =
        fence.open_gate(game::MediaGateRequest::blocking_speech(kGen, kMode, 0, "Speech_Third"));
    CHECK(fence.supply_feedback_and_ack(sp3, kGen, kMode, game::make_speech_done_feedback("Speech_Third", false)) ==
          game::MediaGateAckStatus::Acknowledged);
    CHECK(fence.supply_feedback_and_ack(sp1, kGen, kMode, game::make_speech_done_feedback("Speech_First", true)) ==
          game::MediaGateAckStatus::Acknowledged);
    CHECK(!fence.has_active_gate(kGen, kMode));

    r = game::poll_with_media_gate(poller, fence, kGen, kMode, 66, base, admit, nullptr, step_one);
    CHECK(!r.held_by_media_gate && r.reserved_feedback_drained == 2 && r.poll.ticked && sim_tick == 1);
    CHECK(drained_ids.size() == 2 && drained_ids[0] == sp1 && drained_ids[1] == sp3);
    CHECK(drained_notes[0].kind == alamo::sim::StoryUiEvent::SpeechDone && drained_notes[0].name == "Speech_First" &&
          drained_notes[0].tactical);
    CHECK(drained_notes[1].kind == alamo::sim::StoryUiEvent::SpeechDone && drained_notes[1].name == "Speech_Third" &&
          !drained_notes[1].tactical);
}

// #1927 (Simulation 13b): Saturated normal CommandAdmissionQueue inbox cannot block reserved media feedback or acks.
void media_gate_full_normal_inbox_1927() {
    game::CommandAdmissionQueue normal_inbox(2, 4);
    game::MediaGateFence fence;
    game::SimGatePoller poller(33, 33);
    const game::SimGateInput base = running();
    constexpr uint64_t kGen = 1;
    constexpr uint64_t kMode = 1;

    // 100% saturate the normal player-order inbox.
    CHECK(normal_inbox.enqueue_command(kGen, kMode, alamo::commands::ev::stop()).accepted());
    CHECK(normal_inbox.enqueue_command(kGen, kMode, alamo::commands::ev::stop()).accepted());
    const auto overflow = normal_inbox.enqueue_command(kGen, kMode, alamo::commands::ev::stop());
    CHECK(overflow.refused() && overflow.refusal == game::AdmissionRefusal::InboxFull);
    CHECK(normal_inbox.inbox_size() == normal_inbox.inbox_capacity());

    // Open a PausingMovie gate while the normal inbox is completely full.
    const game::MediaGateOpId op =
        fence.open_gate(game::MediaGateRequest::pausing_movie(kGen, kMode, 0, "FullInbox_Movie"));
    CHECK(op != game::kNoMediaGateOpId && fence.has_active_gate(kGen, kMode));

    // Reserved channel accepts STORY_MOVIE_DONE + ack with zero deadlock while normal_inbox stays 100% full.
    CHECK(fence.supply_feedback_and_ack(op, kGen, kMode, game::make_movie_done_feedback("FullInbox_Movie")) ==
          game::MediaGateAckStatus::Acknowledged);
    CHECK(normal_inbox.inbox_size() == 2);  // untouched and still 100% full

    uint64_t sim_tick = 0;
    uint32_t feedback_admitted = 0;
    auto admit = [&](const game::MediaGateFeedback& fb) {
        alamo::sim::StoryUiNotification n;
        CHECK(game::read_story_ui_event(fb.event, n) && n.kind == alamo::sim::StoryUiEvent::MovieDone &&
              n.name == "FullInbox_Movie");
        ++feedback_admitted;
    };
    auto step_one = [&](uint64_t& after) -> bool {
        CHECK(feedback_admitted == 1);
        ++sim_tick;
        after = sim_tick;
        return true;
    };

    const auto r = game::poll_with_media_gate(poller, fence, kGen, kMode, 0, base, admit, nullptr, step_one);
    CHECK(!r.held_by_media_gate && r.reserved_feedback_drained == 1 && r.poll.ticked && sim_tick == 1);
    CHECK(normal_inbox.inbox_size() == 2);
}

// #1927 (Simulation 13b): Stalled main thread never hangs owner wait on out-of-band cancellation or mode retirement.
void media_gate_stalled_main_and_cancel_1927() {
    game::MediaGateFence fence;
    constexpr uint64_t kGen = 1;
    constexpr uint64_t kMode = 1;

    const game::MediaGateOpId op =
        fence.open_gate(game::MediaGateRequest::pausing_movie(kGen, kMode, 5, "Stalled_Movie"));
    CHECK(op != game::kNoMediaGateOpId);

    // 0 ms timeout reports TimedOut immediately while main is stalled.
    CHECK(fence.wait_until_clear(kGen, kMode, 0) == game::MediaGateWaitResult::TimedOut);

    // Spawn an owner thread waiting up to 10 s while main is completely stalled; request_cancel() wakes it immediately.
    std::atomic<bool> waiting{false};
    game::MediaGateWaitResult result = game::MediaGateWaitResult::TimedOut;
    const auto t0 = std::chrono::steady_clock::now();
    std::thread owner([&]() {
        waiting.store(true, std::memory_order_release);
        result = fence.wait_until_clear(kGen, kMode, 10000);
    });
    while (!waiting.load(std::memory_order_acquire)) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    fence.request_cancel();
    owner.join();
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();

    CHECK(result == game::MediaGateWaitResult::Cancelled);
    CHECK(fence.cancel_requested() && fence.stats().cancelled_waits == 1);
    CHECK(elapsed_ms < 2000);
    CHECK(fence.open_gate(game::MediaGateRequest::pausing_movie(kGen, kMode, 6, "AfterCancel")) ==
          game::kNoMediaGateOpId);
    CHECK(fence.acknowledge(op, kGen, kMode) == game::MediaGateAckStatus::Cancelled);

    // Clearing cancel and verifying retire_mode wakes a stalled waiter immediately.
    fence.clear_cancel();
    CHECK(!fence.cancel_requested());
    std::atomic<bool> waiting2{false};
    game::MediaGateWaitResult result2 = game::MediaGateWaitResult::TimedOut;
    std::thread owner2([&]() {
        waiting2.store(true, std::memory_order_release);
        result2 = fence.wait_until_clear(kGen, kMode, 10000);
    });
    while (!waiting2.load(std::memory_order_acquire)) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    fence.retire_mode(kGen + 1, 1);
    owner2.join();
    CHECK(result2 == game::MediaGateWaitResult::GenerationRetired);
    CHECK(fence.active_gate_count() == 0);
}

// #1927 (Simulation 13b): Stale generation, stale mode, unknown op ID, and duplicate completions are ignored safely.
void media_gate_stale_and_duplicate_1927() {
    game::MediaGateFence fence;
    constexpr uint64_t kGen = 3;
    constexpr uint64_t kMode = 2;

    const game::MediaGateOpId op1 =
        fence.open_gate(game::MediaGateRequest::pausing_movie(kGen, kMode, 10, "Movie_A"));
    CHECK(op1 != game::kNoMediaGateOpId);

    // Wrong generation and wrong mode acks are rejected as stale and leave the gate open.
    CHECK(fence.acknowledge(op1, kGen - 1, kMode) == game::MediaGateAckStatus::StaleGeneration);
    CHECK(fence.acknowledge(op1, kGen, kMode + 1) == game::MediaGateAckStatus::StaleMode);
    CHECK(!fence.supply_feedback(op1, kGen - 1, kMode, game::make_movie_done_feedback("Movie_A")));
    CHECK(!fence.supply_feedback(op1, kGen, kMode + 1, game::make_movie_done_feedback("Movie_A")));
    CHECK(fence.has_active_gate(kGen, kMode));

    // Unknown op ID is ignored cleanly.
    CHECK(fence.acknowledge(99999, kGen, kMode) == game::MediaGateAckStatus::UnknownOrDuplicate);
    CHECK(!fence.supply_feedback(99999, kGen, kMode, game::make_movie_done_feedback("Ghost")));

    // Duplicate feedback supply for the same active op is ignored; only 1 reserved feedback is stored.
    CHECK(fence.supply_feedback(op1, kGen, kMode, game::make_movie_done_feedback("Movie_A")));
    CHECK(!fence.supply_feedback(op1, kGen, kMode, game::make_movie_done_feedback("Movie_A")));
    CHECK(fence.pending_reserved_feedback_count() == 1);

    // Real ack succeeds, then duplicate ack for already-completed op1 is ignored safely.
    CHECK(fence.acknowledge(op1, kGen, kMode) == game::MediaGateAckStatus::Acknowledged);
    CHECK(fence.acknowledge(op1, kGen, kMode) == game::MediaGateAckStatus::UnknownOrDuplicate);
    CHECK(!fence.supply_feedback(op1, kGen, kMode, game::make_movie_done_feedback("Movie_A")));

    // Mode retirement discards pending old-epoch gates and turns late opens/acks into stale_ignored.
    const game::MediaGateOpId op2 =
        fence.open_gate(game::MediaGateRequest::blocking_speech(kGen, kMode, 11, "Speech_Old"));
    CHECK(op2 != game::kNoMediaGateOpId);
    fence.retire_mode(kGen + 1, 1);
    CHECK(fence.active_gate_count() == 0 && fence.pending_reserved_feedback_count() == 0);
    CHECK(fence.acknowledge(op2, kGen, kMode) == game::MediaGateAckStatus::StaleGeneration);
    CHECK(fence.acknowledge(op2, kGen + 1, kMode) == game::MediaGateAckStatus::StaleMode);
    CHECK(fence.open_gate(game::MediaGateRequest::pausing_movie(kGen, kMode, 12, "LateOpen")) ==
          game::kNoMediaGateOpId);

    const game::MediaGateStats st = fence.stats();
    CHECK(st.gates_opened == 2 && st.gates_acknowledged == 1);
    CHECK(st.stale_ignored == 7);      // 2 wrong-gen/mode acks + 2 wrong-gen/mode fb + 2 post-retire acks + 1 stale open
    CHECK(st.duplicate_ignored == 5);  // unknown ack + unknown fb + dup fb + dup ack + post-ack fb
    CHECK(std::string_view(game::media_gate_kind_name(game::MediaGateKind::PausingMovie)) == "pausing_movie");
    CHECK(std::string_view(game::media_gate_ack_status_name(game::MediaGateAckStatus::MissingRequiredFeedback)) ==
          "missing_required_feedback");
    CHECK(std::string_view(game::media_gate_wait_result_name(game::MediaGateWaitResult::GenerationRetired)) ==
          "generation_retired");
}

// #1927 (Simulation 13b): Presentation-only media never registers in MediaGateFence and never stalls simulation ticks.
void media_gate_presentation_only_non_blocking_1927() {
    game::SimGatePoller poller(33, 33);
    game::MediaGateFence fence;
    const game::SimGateInput base = running();
    constexpr uint64_t kGen = 1;
    constexpr uint64_t kMode = 1;
    uint64_t sim_tick = 0;

    // Collect presentation-only reward cues (SFX, non-pausing advisor head, stop advisor head).
    std::vector<game::StoryMediaCue> cues;
    game::story_reward_media("SFX", {"SFX_UI_Click"}, cues);
    game::story_reward_media("COMMANDBAR_MOVIE", {"Admiral_Loop", "1"}, cues);
    game::story_reward_media("STOP_COMMANDBAR_MOVIE", {}, cues);
    CHECK(cues.size() == 3);

    // Presentation-only cues never open gates on MediaGateFence.
    CHECK(fence.active_gate_count() == 0 && !fence.has_active_gate(kGen, kMode));

    auto step_one = [&](uint64_t& after) -> bool {
        ++sim_tick;
        after = sim_tick;
        return true;
    };

    // Every controlled clock period advances unimpeded with zero holds.
    for (uint32_t i = 0; i < 5; ++i) {
        const auto r = game::poll_with_media_gate(poller, fence, kGen, kMode, i * 33u, base, nullptr, nullptr, step_one);
        CHECK(!r.held_by_media_gate && r.poll.hold == SimHold::None && r.poll.ticked);
        CHECK(r.poll.tick_after == static_cast<uint64_t>(i + 1));
    }
    CHECK(sim_tick == 5 && fence.stats().gates_opened == 0);
}

// Inline reference model matching CampaignPollSchedule (game_display.cpp) for tick-for-tick parity checks.
struct RefInlineSchedule {
    uint32_t previous_ms = 0;
    uint32_t delay_ms = 0;
    bool polled = false;

    bool begin(uint32_t now_ms) {
        if (now_ms < previous_ms) *this = {};
        polled = !delay_ms || (now_ms - previous_ms >= delay_ms);
        return polled;
    }
    uint32_t after_present(uint32_t now_ms) {
        if (!polled) return 0;
        polled = false;
        delay_ms = alamo::sim::present_delay_ms(previous_ms, now_ms);
        previous_ms = now_ms;
        return delay_ms;
    }
    void reset() { *this = {}; }
};

// #1937 (19a.1): CampaignPollChannel exact parity with inline CampaignPollSchedule across capped 60 Hz,
// uncapped 1 ms (4 ms floor + intermediate draw-only renders), slow 50 ms, minimized/restored, pause/resume,
// and uint32 clock wrap.
void campaign_poll_channel_parity_and_wrap_1937() {
    constexpr uint64_t kGen = 5;
    constexpr uint32_t kMode = 2;
    game::CampaignPollChannel ch;
    ch.set_active_epoch(kGen, kMode);
    ch.enable_trace(true);
    RefInlineSchedule ref;
    uint64_t fid = 0;

    auto step_frame = [&](uint32_t begin_ms, uint32_t present_ms) {
        ++fid;
        const bool ref_polled = ref.begin(begin_ms);
        const uint32_t ref_delay = ref.after_present(present_ms);

        CHECK(ch.post_begin(kGen, kMode, fid, begin_ms));
        const game::PollDecision dec = ch.drain_next_decision();
        CHECK(dec.should_tick == ref_polled);
        if (dec.should_tick) CHECK(dec.tick_now_ms == begin_ms && dec.frame_id == fid);

        CHECK(ch.post_after_present(kGen, kMode, fid, present_ms));
        const game::PollDecision after_dec = ch.drain_next_decision();
        CHECK(!after_dec.should_tick);

        const auto tr = ch.trace();
        CHECK(!tr.empty() && tr.back().frame_id == fid);
        CHECK(tr.back().polled == ref_polled);
        CHECK(tr.back().armed_delay_ms == ref_delay);
    };

    // 1. Capped 60 Hz (16/17 ms frames): every frame eligible, armed delay stays 0.
    uint32_t t = 1000;
    for (int i = 0; i < 6; ++i) {
        step_frame(t, t + 2);
        t += (i % 2 == 0) ? 16u : 17u;
    }
    CHECK(ch.stats().polls_executed == 6 && ch.stats().polls_skipped_delay == 0);

    // 2. Uncapped 1 ms frames: 4 ms floor; intervening draw-only frames leave armed deadline intact.
    ch.post_reset(kGen, kMode, ++fid, 100);
    ref.reset();
    CHECK(!ch.drain_next_decision().should_tick);
    step_frame(100, 100);  // first frame after reset: polled, delay=0, prev=100
    step_frame(101, 101);  // polled, delay=present_delay_ms(100,101)=3, prev=101
    step_frame(102, 102);  // skipped (1 < 3), unpolled AfterPresent ignored, prev stays 101
    step_frame(103, 103);  // skipped (2 < 3), unpolled AfterPresent ignored, prev stays 101
    step_frame(104, 105);  // eligible (3 >= 3), delay=present_delay_ms(101,105)=0, prev=105
    step_frame(106, 106);  // eligible, delay=3, prev=106
    step_frame(108, 108);  // skipped (2 < 3)
    step_frame(109, 109);  // eligible (3 >= 3)
    CHECK(ch.stats().polls_skipped_delay == 3);
    CHECK(ch.stats().after_present_ignored_unpolled == 3);

    // 3. Slow 50 ms frames, minimized (16 ms), restored (1 ms).
    step_frame(160, 165);
    step_frame(215, 220);
    for (int i = 0; i < 4; ++i) step_frame(236u + static_cast<uint32_t>(i) * 16u, 238u + static_cast<uint32_t>(i) * 16u);
    step_frame(300, 300);
    step_frame(301, 301);
    step_frame(302, 302);  // skipped under 4 ms floor after restore

    // 4. Pause/resume via post_reset clears pending delay immediately.
    CHECK(ch.post_reset(kGen, kMode, ++fid, 303));
    ref.reset();
    CHECK(!ch.drain_next_decision().should_tick);
    step_frame(303, 303);  // immediately eligible despite < 3 ms since 301
    CHECK(ch.stats().resets == 2);

    // 5. uint32 clock wrap across Begin (0xFFFFFFFC -> 0x00000004) and across Begin->AfterPresent.
    CHECK(ch.post_reset(kGen, kMode, ++fid, 0xFFFFFFF0u));
    ref.reset();
    CHECK(!ch.drain_next_decision().should_tick);
    step_frame(0xFFFFFFFAu, 0xFFFFFFFAu);
    step_frame(0xFFFFFFFCu, 0xFFFFFFFCu);  // arms delay = 2, prev = 0xFFFFFFFC
    step_frame(0x00000004u, 0x00000004u);  // wrap detected on Begin -> timer_wraps++, eligible!
    CHECK(ch.stats().timer_wraps == 1);

    // Wrap between Begin (0xFFFFFFFE) and AfterPresent (0x00000002).
    CHECK(ch.post_reset(kGen, kMode, ++fid, 0xFFFFFFF8u));
    ref.reset();
    CHECK(!ch.drain_next_decision().should_tick);
    step_frame(0xFFFFFFFCu, 0xFFFFFFFCu);
    step_frame(0xFFFFFFFEu, 0x00000002u);  // wrap detected on AfterPresent -> delay=0, prev=2
    CHECK(ch.stats().timer_wraps == 2);
    step_frame(0x00000003u, 0x00000003u);  // arms delay = 3 (4 - 1)
    step_frame(0x00000004u, 0x00000004u);  // skipped (1 < 3)
    step_frame(0x00000006u, 0x00000006u);  // eligible (3 >= 3)
}

// #2040: the App loop's frame ids. frame() posts Begin with frames_ and increments it at its end; the AfterPresent
// after the limiter must carry the id the frame had when it began (App::run's presented_frame). With matching ids every
// polled frame arms its delay and no AfterPresent is ignored; with the incremented id (the old App::run) every one was.
void campaign_poll_after_present_frame_id_2040() {
    constexpr uint64_t kGen = 5;
    constexpr uint32_t kMode = 6;
    auto run = [&](bool fixed) {
        game::CampaignPollChannel ch(32);
        ch.set_active_epoch(kGen, kMode);
        uint64_t frames = 10;
        uint32_t t = 1000;
        for (int i = 0; i < 8; ++i, t += 16) {
            const uint64_t presented = frames;
            CHECK(ch.post_begin(kGen, kMode, frames, t));  // frame(): step_dedicated_live_session
            (void)ch.drain_next_decision();                // the owner thread
            ++frames;                                      // the end of frame()
            CHECK(ch.post_after_present(kGen, kMode, fixed ? presented : frames, t + 1));
            while (ch.drain_next_decision().should_tick) {
            }
        }
        return ch.stats();
    };
    const game::CampaignPollStats ok = run(true);
    CHECK(ok.polls_executed == 8 && ok.after_present_armed == 8 && ok.after_present_ignored_unpolled == 0);
    const game::CampaignPollStats old = run(false);
    CHECK(old.after_present_armed == 0 && old.after_present_ignored_unpolled == 8);
}

// #2077: the wake callback calls into its SimOwner, so clearing it must wait for a call in flight: the caller destroys
// the owner next.
void campaign_poll_channel_clearing_the_wake_waits_2077() {
    constexpr uint64_t kGen = 1;
    constexpr uint32_t kMode = 1;
    {  // one call held open while the callback is cleared
        game::CampaignPollChannel ch;
        ch.set_active_epoch(kGen, kMode);
        std::atomic<bool> entered{false}, returned{false};
        ch.set_wake_callback([&] {
            entered.store(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            returned.store(true);
        });
        std::thread signaller([&] { ch.post_begin(kGen, kMode, 1, 100); });
        while (!entered.load()) std::this_thread::yield();
        ch.set_wake_callback({});
        CHECK(returned.load());
        signaller.join();
    }
    // Owners come and go under a thread that never stops signalling (a use-after-free under ASan when the clear is early).
    game::CampaignPollChannel ch;
    ch.set_active_epoch(kGen, kMode);
    std::atomic<bool> stop{false};
    std::thread signaller([&] {
        for (uint64_t frame = 1; !stop.load(); ++frame) ch.post_begin(kGen, kMode, frame, static_cast<uint32_t>(frame));
    });
    for (int i = 0; i < 500; ++i) {
        auto wakes = std::make_unique<std::atomic<uint32_t>>(0);
        ch.set_wake_callback([w = wakes.get()] { w->fetch_add(1); });
        while (wakes->load() == 0) std::this_thread::yield();
        ch.set_wake_callback({});
        wakes.reset();
    }
    stop.store(true);
    signaller.join();
}

// #1937 (19a.1): Delayed delivery of Begin/AfterPresent pairs, stale epoch rejection, wake callback,
// and bounded queue overflow (200 signals without draining -> stays bounded, zero catch-up burst).
void campaign_poll_channel_delayed_stale_and_overflow_1937() {
    constexpr uint64_t kGen = 3;
    constexpr uint32_t kMode = 4;

    // 1. Delayed delivery: enqueue 5 frames (10 signals) including 1 ms uncapped + a +500 ms gap before draining.
    game::CampaignPollChannel ch(32);
    std::atomic<uint32_t> wakes{0};
    ch.set_wake_callback([&] { wakes.fetch_add(1, std::memory_order_relaxed); });
    ch.set_active_epoch(kGen, kMode);

    CHECK(ch.post_begin(kGen, kMode, 1, 100));
    CHECK(ch.post_after_present(kGen, kMode, 1, 100));
    CHECK(ch.post_begin(kGen, kMode, 2, 101));
    CHECK(ch.post_after_present(kGen, kMode, 2, 101));
    CHECK(ch.post_begin(kGen, kMode, 3, 102));
    CHECK(ch.post_after_present(kGen, kMode, 3, 102));
    CHECK(ch.post_begin(kGen, kMode, 4, 602));  // #2064: the newest frame: the backlog's only poll
    CHECK(ch.post_after_present(kGen, kMode, 4, 602));
    CHECK(wakes.load(std::memory_order_relaxed) == 8);
    CHECK(ch.pending_count() == 8);

    std::vector<uint64_t> ticked_frames;
    while (true) {
        const game::PollDecision d = ch.drain_next_decision();
        if (!d.should_tick) break;
        ticked_frames.push_back(d.frame_id);
    }
    CHECK(ticked_frames == (std::vector<uint64_t>{4}));  // #2064: frames 1-3 superseded, no catch-up
    CHECK(ch.stats().polls_executed == 1 && ch.stats().polls_skipped_delay == 0 && ch.stats().polls_superseded == 3);
    CHECK(ch.stats().after_present_armed == 1 && ch.stats().after_present_ignored_unpolled == 3);
    CHECK(!ch.has_pending());

    // 2. Stale session_generation and stale mode_instance rejected cleanly without waking owner.
    const uint32_t wakes_before_stale = wakes.load(std::memory_order_relaxed);
    CHECK(!ch.post_begin(kGen - 1, kMode, 10, 700));
    CHECK(!ch.post_after_present(kGen + 1, kMode, 10, 700));
    CHECK(!ch.post_begin(kGen, kMode - 1, 11, 700));
    CHECK(!ch.post_after_present(kGen, kMode + 1, 11, 700));
    CHECK(wakes.load(std::memory_order_relaxed) == wakes_before_stale);
    CHECK(ch.stats().rejected_stale_gen == 2 && ch.stats().rejected_stale_mode == 2);

    // Queued valid signals are purged on mode change.
    CHECK(ch.post_begin(kGen, kMode, 12, 710));
    CHECK(ch.post_after_present(kGen, kMode, 12, 710));
    CHECK(ch.pending_count() == 2);
    ch.set_active_epoch(kGen, kMode + 1);
    CHECK(ch.pending_count() == 0);
    CHECK(ch.stats().rejected_stale_mode == 4);
    CHECK(ch.stats().resets == 1);

    // 3. Bounded queue overflow: push 200 signals (100 frames) without draining into capacity 16.
    game::CampaignPollChannel small_ch(/*capacity=*/16);
    small_ch.set_active_epoch(1, 2);
    for (uint64_t i = 1; i <= 100; ++i) {
        const uint32_t ms = 1000u + static_cast<uint32_t>(i) * 16u;
        CHECK(small_ch.post_begin(1, 2, i, ms));
        CHECK(small_ch.post_after_present(1, 2, i, ms));
    }
    CHECK(small_ch.pending_count() == 16);
    CHECK(small_ch.stats().high_water == 16);
    CHECK(small_ch.stats().dropped_overflow == 184);

    // #2064: draining the backlog runs one tick, for the newest frame: no catch-up burst.
    uint32_t drained_ticks = 0;
    uint64_t prev_fid = 0;
    while (true) {
        const game::PollDecision d = small_ch.drain_next_decision();
        if (!d.should_tick) break;
        CHECK(d.frame_id > prev_fid);
        prev_fid = d.frame_id;
        ++drained_ticks;
    }
    CHECK(drained_ticks == 1);
    CHECK(prev_fid == 100);
    CHECK(small_ch.pending_count() == 0);
}


// #1937 (19a.2): Live SimOwner + CampaignPollChannel with ZERO frames arriving:
//   - sim stays idle (no unintended ticks) while no Begin signals are posted;
//   - stale-epoch signals (wrong generation / wrong mode_instance) are rejected;
//   - controls (Pause, SingleStep, Resume), async save eligibility, async save checkpoint, and
//     out-of-band cancel (stop_and_join) are ALL serviced immediately with zero frame signals.
void campaign_poll_zero_frames_services_controls_save_cancel_1937() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "alamo_sim_gate_campaign_1937";
    const fs::path saves_dir = root / "saves";
    std::error_code ec;
    alamo::remove_all_long(root, ec);
    fs::create_directories(saves_dir, ec);
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code e;
            alamo::remove_all_long(p, e);
        }
    } cleanup{root};

    const fs::path x = root / "Data/XML";
    alamo::test::write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>Types.xml</File></GameObjectFiles>\n");
    alamo::test::write_file(
        x / "Types.xml",
        alamo::test::with_galactic_dummies(
            "<GS>"
            "<Planet Name=\"P_Gate\"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain>"
            "<Planet_Credit_Value>50</Planet_Credit_Value><Galactic_Position>0.0, 0.0, 0.0</Galactic_Position></Planet>"
            "<SpaceUnit Name=\"Gate_Ship\"><Affiliation>Empire</Affiliation><Hyperspace>Yes</Hyperspace>"
            "<Hyperspace_Speed>1.0</Hyperspace_Speed><Population_Value>1</Population_Value></SpaceUnit>"
            "</GS>\n"));
    alamo::test::write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
    alamo::test::write_file(x / "FactionFiles.xml", "<FactionFiles><File>Factions.xml</File></FactionFiles>\n");
    alamo::test::write_file(
        x / "Factions.xml",
        "<Factions><Faction Name=\"Empire\"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets>"
        "<Base_Population_Capacity>20</Base_Population_Capacity></Faction></Factions>\n");
    alamo::test::write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    alamo::test::write_file(x / "CampaignFiles.xml", "<CampaignFiles><File>Campaigns.xml</File></CampaignFiles>\n");
    alamo::test::write_file(
        x / "Campaigns.xml",
        "<Campaigns><Campaign Name=\"GC_GATE\"><Locations>P_Gate</Locations>"
        "<Starting_Active_Player>Empire</Starting_Active_Player>"
        "<Starting_Credits>Empire, 500</Starting_Credits>"
        "<AI_Player_Control>Empire, None</AI_Player_Control>"
        "<Starting_Forces>Empire, P_Gate, Gate_Ship</Starting_Forces>"
        "</Campaign></Campaigns>\n");
    alamo::test::write_file(
        x / "GameConstants.xml",
        "<GameConstants><Damage_Types>Damage_Default</Damage_Types><Armor_Types>Armor_Default</Armor_Types></GameConstants>\n");

    game::GameData data;
    std::string err;
    CHECK(game::load_game_data_dir(alamo::path_to_utf8(root), data, &err));
    if (!err.empty()) return;

    alamo::jobs::JobSystem jobs(alamo::jobs::JobSystemConfig{2});
    game::CommandAdmissionQueue admission;
    game::LiveSessionConfig cfg;
    cfg.data = &data;
    cfg.sim_js = &jobs;
    cfg.saves_dir = alamo::path_to_utf8(saves_dir);
    cfg.admission_queue = &admission;
    cfg.session_generation = 7;
    cfg.start_paused = false;
    cfg.realtime_pacing = true;
    cfg.spec.kind = game::SessionKind::Campaign;
    cfg.spec.campaign = "GC_GATE";
    cfg.spec.faction = "Empire";
    cfg.spec.seed = 1937;
    cfg.spec.ask_battle_choice = true;
    cfg.campaign_poll_capacity = 32;

    game::LiveSessionHost host;
    CHECK(host.start(std::move(cfg), &err));
    CHECK(host.campaign_poll() != nullptr);
    const uint64_t gen = host.session_generation();
    const uint64_t initial_mode = host.mode_instance();
    CHECK(initial_mode >= 2);
    CHECK(!host.in_battle());

    auto latest_frame = [&]() -> uint64_t {
        const auto pub = host.owner() ? host.owner()->latest_publication() : nullptr;
        return pub ? pub->timing.sim_frame : 0;
    };

    // 1. With ZERO frames posted, campaign stays idle (no ticks run on its own).
    const uint64_t tick0 = latest_frame();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(latest_frame() == tick0);

    // 2. Stale-epoch signals (wrong generation / wrong mode_instance) are rejected directly on channel.
    auto* poll = host.campaign_poll();
    CHECK(!poll->post_begin(gen + 1, static_cast<uint32_t>(initial_mode), 1, 100));
    CHECK(!poll->post_begin(gen, static_cast<uint32_t>(initial_mode + 1), 2, 100));
    const auto st = host.campaign_poll_stats();
    CHECK(st.rejected_stale_gen == 1 && st.rejected_stale_mode == 1);

    // 3. Controls (Pause, SingleStep, Resume) are serviced immediately even with ZERO frames arriving.
    auto wait_acks = [&](size_t want) {
        std::vector<game::AdmissionAck> acks;
        const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (acks.size() < want && std::chrono::steady_clock::now() < dl) {
            std::vector<game::AdmissionAck> chunk;
            admission.take_replies(chunk);
            for (auto& a : chunk) acks.push_back(std::move(a));
            if (acks.size() < want) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return acks;
    };

    CHECK(admission.enqueue_control(gen, initial_mode, {game::ControlOpKind::Pause}).accepted());
    CHECK(host.wake_controls());
    const auto pause_acks = wait_acks(1);
    CHECK(pause_acks.size() == 1 && pause_acks[0].scheduled());

    // FastForward toggle is also serviced immediately with ZERO frame signals arriving.
    CHECK(admission.enqueue_control(gen, initial_mode, {game::ControlOpKind::SetFastForward, true}).accepted());
    CHECK(admission.enqueue_control(gen, initial_mode, {game::ControlOpKind::SetFastForward, false}).accepted());
    CHECK(host.wake_controls());
    const auto ff_acks = wait_acks(2);
    CHECK(ff_acks.size() == 2 && ff_acks[0].scheduled() && ff_acks[1].scheduled());

    CHECK(admission.enqueue_control(gen, initial_mode, {game::ControlOpKind::Resume}).accepted());
    CHECK(host.wake_controls());
    const auto resume_acks = wait_acks(1);
    CHECK(resume_acks.size() == 1 && resume_acks[0].scheduled());

    // 4. Async save eligibility & async save checkpoint service immediately with ZERO frames arriving.
    CHECK(host.request_save_eligibility(42));
    std::optional<game::SaveEligibilityResult> elig;
    {
        const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!elig && std::chrono::steady_clock::now() < dl) {
            elig = host.poll_save_eligibility();
            if (!elig) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    CHECK(elig.has_value() && !elig->cancelled && elig->allowed && elig->dialog_instance == 42);

    game::SaveCheckpointRequest sreq;
    sreq.name = "zero_frame_gate";
    sreq.title = "Zero Frame Gate";
    sreq.saved_at = 1937;
    sreq.dir = alamo::path_to_utf8(saves_dir);
    CHECK(host.request_save(sreq));
    std::optional<game::SaveCheckpointResult> cp;
    {
        const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!cp && std::chrono::steady_clock::now() < dl) {
            cp = host.poll_save_checkpoint();
            if (!cp) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    CHECK(cp.has_value() && cp->ok);
    if (cp && cp->ok) {
        game::GamePresentationSaveData pres{};
        std::string saved_path, werr;
        CHECK(game::write_checkpoint_file(*cp, pres, alamo::path_to_utf8(saves_dir), "zero_frame_gate", &saved_path,
                                          &werr));
        CHECK(fs::exists(saved_path));
    }

    // 5. Out-of-band cancel (stop_and_join) completes promptly with ZERO frames arriving.
    const auto t0 = std::chrono::steady_clock::now();
    host.stop_and_join();
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(elapsed_ms < 2000);
    CHECK(host.owner() == nullptr);
}

}  // namespace

// #2036: the dedicated campaign owner ticks only on the galactic screen with none of the inline gate's holds; the
// inline session flag (null in dedicated play) is not read.
void dedicated_campaign_runs_2036() {
    game::SimGateInput in;
    in.screen = Screen::Galactic;
    in.session = false;
    CHECK(game::dedicated_campaign_runs(in));  // #2062: also under a Fight's battle load screen (the push needs ticks)
    void (*const holds[])(game::SimGateInput&) = {
        [](game::SimGateInput& i) { i.movie_pauses_game = true; }, [](game::SimGateInput& i) { i.battle_zoom = true; },
        [](game::SimGateInput& i) { i.load_intro = true; },        [](game::SimGateInput& i) { i.paused = true; },
        [](game::SimGateInput& i) { i.battle_end_open = true; },   [](game::SimGateInput& i) { i.story_summary_open = true; },
        [](game::SimGateInput& i) { i.probe_hold = true; },        [](game::SimGateInput& i) { i.script_hold = true; },
        [](game::SimGateInput& i) { i.screen = Screen::Battle; },  [](game::SimGateInput& i) { i.screen = Screen::Menu; },
    };
    for (const auto set : holds) {
        game::SimGateInput held = in;
        set(held);
        CHECK(!game::dedicated_campaign_runs(held));
    }
}

ALAMO_TEST_MAIN("alamo_game_sim_gate_tests") {
    holds();
    dedicated_campaign_runs_2036();                     // #2036
    schedules();
    retreat();
    scripted_clock_and_controls_1915();                 // #1915 (06)
    media_gate_pausing_movie_1927();                    // #1927 (13b)
    media_gate_cinematic_rate_lock_1927();              // #1927 (13b)
    media_gate_blocking_speech_1927();                  // #1927 (13b)
    media_gate_full_normal_inbox_1927();                // #1927 (13b)
    media_gate_stalled_main_and_cancel_1927();          // #1927 (13b)
    media_gate_stale_and_duplicate_1927();              // #1927 (13b)
    media_gate_presentation_only_non_blocking_1927();   // #1927 (13b)
    campaign_poll_channel_parity_and_wrap_1937();       // #1937 (19a.1)
    campaign_poll_channel_clearing_the_wake_waits_2077();
    campaign_poll_channel_delayed_stale_and_overflow_1937();  // #1937 (19a.1)
    campaign_poll_after_present_frame_id_2040();  // #2040
    campaign_poll_zero_frames_services_controls_save_cancel_1937();  // #1937 (19a.2)
    return ::alamo::test::report("alamo_game_sim_gate_tests");
}
