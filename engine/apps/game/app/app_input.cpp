// alamo_game App: special systems, sim stepping, command routing, HUD / galactic / battle / menu input (split from game_main.cpp).
#include "game_app.hpp"
#include "present_latency.hpp"
#include "bench_threaded.hpp"
#include "app_mods.hpp"
#include "options_pages.hpp"  // the game setup pages
#include "alamo/data/values.hpp"  // data::trim
#include "alamo/game/galactic_ability_fx.hpp"  // #331
#include "alamo/game/galactic_pick.hpp"  // #926
#include "alamo/sim/reinforcement.hpp"
#ifdef ALAMO_SIM_HAVE_ANIM
#include "alamo/sim/sim_anim.hpp"  // aud1 t03
#endif
#include "alamo/ui/ground_tint.hpp"  // #731

namespace alamo_game_app {

uint32_t App::panel_kind() const {
    if (screen() != Screen::Galactic || (!session_ && !game::live_session_host_ptr(session_ui_.live_sim))) return 0;
    if (const auto panels = galactic_panels(); panels && panels->actions.special_dialog.open) return panels->actions.special_dialog.kind;
    return session_ui_.panels.preview;
}

// #455: SpecialAbility kind 1 (activate) by the fleet dropped on a g_special_ability row at its own planet. The fleet's own
// id takes the sim's fleet path: the fleet must be at the planet and not moving, and the first member with an accepting
// Ground_Activated ability uses it (0x398670 [M]). False when refused.
bool App::activate_special_fleet(uint32_t fleet_id, uint32_t planet_id) {
    if (!admitted(submit_galactic_special(game::GalacticSpecialAction::activate_fleet(fleet_id, planet_id)))) return false;
    ++totals_.galactic.activations;
    return true;
}

void App::post_tick() {
    if (ft_.ticks_ran < 255u) ++ft_.ticks_ran;
    struct SnapshotTimer {
        Clock::time_point t0;
        float& out;
        ~SnapshotTimer() { out += static_cast<float>(ms_since(t0)); }
    } snap_timer{Clock::now(), ft_.snapshot};
    if (opt_.bench_reduced) {
        if (session_->in_battle()) {
            if (!bview_.active()) {
                begin_battle();
                return;
            }
            const auto capture_start = Clock::now();
#ifdef ALAMO_GAME_HAVE_CONTROLS
            std::vector<uint32_t> sel;
            const TacticalHudView hv = build_reduced_tactical_hud_view(*session_, hud_consts_, sel);
            const BattleCaptureOutput res = bview_.capture_with_hud(*session_, hv);
            ft_.hud_copy = static_cast<float>(res.hud_copy_ms);
            ft_.hud_bytes = static_cast<uint32_t>(res.hud_alloc_bytes);
#else
            bview_.capture(*session_);
#endif
            ft_.battle_capture += static_cast<float>(ms_since(capture_start));
        }
        return;
    }
    const bool live_battle_bench = bench_live_battle();
    if (!live_battle_bench) {
        auto& story = session_ui_.live_story;
        story.batch.append(session_ui_.story_capture.capture(*session_, ui_.story_text_lookup(), story.state));
        if (session_->in_battle())  // a battle's events (the galactic tick's travel in the feedback batch)
            audio_.on_events(session_->presentation_events(), data_.types, local_player());
        galactic_feedback(game::capture_galactic_feedback(*session_, local_player(), session_ui_.corruption_speech_seen));
    } else {
        if (!session_->in_battle()) {
            bench_fail(std::string(bench_live_label()) + ": battle ended during replay");
            return;
        }
        if (session_->battle_choice_pending()) {
            bench_fail(std::string(bench_live_label()) + ": unsupported battle prompt");
            return;
        }
        if (session_->pause_requested()) {
            bench_fail(std::string(bench_live_label()) + ": unsupported pause during replay");
            return;
        }
    }
    if (session_->in_battle()) {
        if (!bview_.active()) {
            // Let the menu present and process input between the hidden
            // galaxy's battle push and the new map's GPU upload.
            if (!demo_session() || !driver_.warming()) begin_battle();
            return;
        }
        sync_simplified_colors();  // #468
        const auto capture_start = Clock::now();
        const BattleCaptureOutput res =
            bview_.capture_tick(*session_, menu_.options.camera.show_path_lines, live_battle_bench && !opt_.bench_reduced);
        ft_.battle_capture += static_cast<float>(ms_since(capture_start));
        if (live_battle_bench) {
            ft_.hud_copy = static_cast<float>(res.hud_copy_ms);
            ft_.hud_bytes = static_cast<uint32_t>(res.hud_alloc_bytes);
            if (bench_measuring() && !opt_.bench_ctrl.event_log.empty()) {
                ui_.bench_rt.pending_ticks.push_back(
                    {driver_.bench.rt_ticks, res.tick, res.snapshot_digest, res.hud_digest, res.transient_events,
                     res.transient_digest, 0, 0});
            }
        }
        if (const sim::TacticalBattle* b = session_->battle()) {
            const objects::ObjectStore& st = session_->host().modes().top_tactical()->primary();
            auto& observers = session_ui_.battle.observers;
            pump_battle_post_tick(*b);
            {  // radar pings (deaths, capture-point transitions) and the story's blips: read-only presentation
                const lua::StoryModel* tac_story = nullptr;
#ifdef ALAMO_SIM_HAVE_STORY
                if (const sim::StorySession* sst = session_->host().story()) tac_story = sst->tactical_model();
#endif
                session_ui_.battle.radar.feed.battle_tick(*b, st, data_.types, ui_.hud_types, local_player(), tac_story, radar_.settings, observers.radar_events);
            }
        }
        // Selection mirror <- the synced selection once the local orders were drained.
        if (session_->host().frame() > session_ui_.last_submit_frame) session_ui_.orders.set_selection(synced_selection());
        if (live_battle_bench) {
            session_ui_.story_capture.append_messages(*session_, session_ui_.live_story.batch);
            story_lua_log();
        } else {
            sync_audio_positions();
        }
    } else {
        if (bview_.active()) end_battle();
        if (session_) {
            sync_simplified_colors();  // #468
            capture_galactic_view();
        }
    }
}

// #806 the gate's view of this frame (sim_gate.hpp: one field per hold reason).
static_assert(static_cast<int>(game::SimGateInput::Screen::Menu) == static_cast<int>(Screen::Menu) &&
              static_cast<int>(game::SimGateInput::Screen::SessionLoad) == static_cast<int>(Screen::SessionLoad) &&
              static_cast<int>(game::SimGateInput::Screen::Galactic) == static_cast<int>(Screen::Galactic) &&
              static_cast<int>(game::SimGateInput::Screen::BattleLoad) == static_cast<int>(Screen::BattleLoad) &&
              static_cast<int>(game::SimGateInput::Screen::Battle) == static_cast<int>(Screen::Battle) &&
              static_cast<int>(game::SimGateInput::Screen::Quit) == static_cast<int>(Screen::Quit) &&
              static_cast<int>(game::SimGateInput::Screen::Movie) == static_cast<int>(Screen::Movie),
              "SimGateInput::Screen mirrors the app's Screen (screen_flow.hpp)");
game::SimGateInput App::sim_gate_input() const {
    game::SimGateInput in;
    in.screen = static_cast<game::SimGateInput::Screen>(screen());
    in.session = session_ != nullptr;
    in.probe_hold = script_.control.hold_sim;
    in.script_hold = script_.control.script_hold;
    in.paused = menu_.paused;
    in.battle_end_open = session_ui_.transition.end_open();
    in.story_summary_open = session_ui_.story_summary_open;
    // mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q6): a Pause_Game_While_Playing movie holds the game mode while it plays.
    in.movie_pauses_game = (full_movie_.playing() && full_movie_.pauses_game()) || (advisor_movie_.playing() && advisor_movie_.pauses_game());
    in.battle_zoom = session_ui_.transition.zooming();  // #1250
    in.load_intro = session_ui_.transition.intro();
    in.demo_session = demo_session();  // OI host: the attract demo behind the main menu
    in.attract_idle = in.demo_session && driver_.attract.idle_paused();
    in.demo_in_battle = in.demo_session && session_->in_battle();
    in.battle_view_active = bview_.active();
    in.benchmark = bench_active();
    in.smoke = !opt_.smoke.empty();
    return in;
}

void App::step_sim() {
#ifdef ALAMO_DEV_TOOLS
    if (tools_.timeline) return;  // only a seek advances this replay
#endif
    if (bench_dedicated()) {
        bench_step_sim();
        return;
    }
    if (auto* live = game::live_session_host_ptr(session_ui_.live_sim); live && !session_) {
        step_dedicated_live_session();
        return;
    }
    if (demo_session() && driver_.warming() && session_->in_battle() && !bview_.active()) {
        begin_battle();  // a failed view clears the fade, so this runs only once
        return;
    }
    // #1915 (06): always service queued controls/commands first (including while paused or held by a gate).
    if (session_) drain_and_reconcile_admission();
    const game::SimGateInput start = sim_gate_input();
    const game::SimTickPlan plan = game::sim_tick_plan(start);
    if (session_ && plan.hold != session_ui_.admission.active_gate_hold) {
        submit_control({game::ControlOpKind::SetGateHold, false, plan.hold});
    }
    auto after_tick_reconcile = [this] {
        post_tick();
        if (session_->in_battle()) {
            const auto pub = bview_.latest_publication();
            const uint64_t pub_tick = pub ? pub->timing.tick : session_->ticks();
            if (session_ui_.admission.selection.on_published_tick(pub_tick, synced_selection()))
                session_ui_.orders.set_selection(session_ui_.admission.selection.selection());
        } else if (const auto snap = gview_.latest_snapshot(); snap && snap->panels) {
            const auto auth = game::galactic_authoritative_selection(*snap->panels, session_ui_.admission.selection.selection());
            if (session_ui_.admission.selection.on_published_tick(snap->tick, auth))
                session_ui_.orders.set_selection(session_ui_.admission.selection.selection());
        }
        session_ui_.last_submit_frame = session_ui_.admission.selection.pending() ? UINT64_MAX : 0;
    };
    const bool campaign = plan.schedule == game::SimSchedule::Realtime && screen() == Screen::Galactic;
    if (!campaign) {
        display_.campaign.reset();
        if (display_.campaign_trace.enabled())
            display_.campaign_trace.on_reset(frames_, static_cast<uint32_t>(ms_since(t0_)),
                                             session_ && session_->pause_requested(), session_ && session_->fast_forward_active(),
                                             win_.minimized(), display_.limiter.fps() > 0);
    }
    switch (plan.schedule) {
        case game::SimSchedule::Hold:
            if (session_ && session_ui_.admission.single_step_pending && plan.hold == game::SimHold::None) {
                session_ui_.admission.single_step_pending = false;
                if (session_->single_step_tick()) after_tick_reconcile();
            }
            return;
        case game::SimSchedule::FastRun:  // the demo's / a skirmish's hidden galaxy runs fast until the battle is pushed
        case game::SimSchedule::Smoke:    // a battle start / end ends the frame's ticks (the presentation catches up)
            for (int i = 0; i < plan.max_ticks && game::sim_keeps_ticking(plan, start, sim_gate_input()); ++i)
                if (session_->tick()) after_tick_reconcile();
            return;
        case game::SimSchedule::Benchmark:  // BM2a: the benchmark's own schedule (app_benchmark.cpp)
            bench_step_sim();
            return;
        case game::SimSchedule::Realtime: break;
    }
    if (session_ && session_ui_.admission.single_step_pending) {
        session_ui_.admission.single_step_pending = false;
        if (session_->single_step_tick()) after_tick_reconcile();
        return;
    }
    const auto now = static_cast<uint32_t>(ms_since(t0_));
    const auto snap0 = campaign && display_.campaign_trace.enabled() ? gview_.latest_snapshot() : nullptr;
    const uint64_t tick0 = snap0 ? snap0->tick : (session_ ? session_->ticks() : 0u);
    const bool polled = !campaign || display_.campaign.begin(now);
    bool ticked = false;
    if (polled && session_->loop_iteration(now)) {
        ticked = true;
        if (demo_session()) driver_.demo.begin_tick(now_s_);
        after_tick_reconcile();
        motion_.tick();
    }
    if (campaign && display_.campaign_trace.enabled()) {
        const auto snap1 = gview_.latest_snapshot();
        display_.campaign_trace.on_poll(frames_, now, polled, ticked, tick0, snap1 ? snap1->tick : session_->ticks(),
                                        snap1 ? snap1->mode_frame : 0, session_->pause_requested(),
                                        session_->fast_forward_active(), win_.minimized(), display_.limiter.fps() > 0);
    }
}

std::vector<uint32_t> App::synced_selection() const {
    std::vector<uint32_t> v;
    if (!session_) return v;
    for (const objects::ObjectId id : session_->host().selection(static_cast<uint8_t>(local_player()))) v.push_back(static_cast<uint32_t>(id));
    std::sort(v.begin(), v.end());
    return v;
}

// Unit responses (legacy docs/re/AUDIO.md 3.3; #805 / #1914 05c): GameAudioHost::respond picks the units, the speaker
// and the line. In tactical battles, reads ONLY immutable CopiedOrderFacts published alongside the battle view plus
// current local modifiers (never live ObjectStore or TacticalBattle reads).
void App::respond(const commands::EventData& ev) {
    if (!session_ && !bview_.active()) return;
    GameAudioHost::OrderWorld world;
    world.local_player = local_player();
    world.selection = session_ui_.orders.selection();
    world.take_click_added = [this] { return session_ui_.orders.take_click_added(); };
    world.alt = controls_.world.alt();
    world.shift = controls_.world.shift();
    if (screen() == Screen::Battle || bview_.active()) {
        const auto pub = bview_.latest_publication();
        const auto facts = pub ? published_order_facts(*pub) : nullptr;
        if (!facts) return;
        world.tactical = true;
        world.copied = facts.get();
        audio_.respond(data_.types, ev, world);
        return;
    }
    if (const auto panels = galactic_panels()) {
        world.tactical = false;
        world.galactic_panels = panels.get();
        audio_.respond(data_.types, ev, world);
    }
}

game::AdmissionAck App::drain_and_reconcile_admission(game::RequestId track) {
    game::AdmissionAck tracked;
    if (session_) {
        const auto summary = session_ui_.admission.queue().drain_on_owner(
            *session_, session_ui_.admission.session_generation, session_->active_mode_instance());
        if (summary.gate_hold_update) session_ui_.admission.active_gate_hold = *summary.gate_hold_update;
        if (summary.single_step_requested) session_ui_.admission.single_step_pending = true;
    } else if (!game::live_session_host_ptr(session_ui_.live_sim)) {
        return tracked;
    }
    std::vector<game::AdmissionAck> replies;
    session_ui_.admission.queue().take_replies(replies);
    if (replies.empty()) return tracked;
    const auto panels = (session_ && !session_->in_battle()) ? galactic_panels() : nullptr;
    const std::vector<uint32_t> synced =
        !session_ ? session_ui_.orders.selection()
                  : (session_->in_battle()
                         ? synced_selection()
                         : (panels ? game::galactic_authoritative_selection(*panels, session_ui_.admission.selection.confirmed_selection())
                                   : session_ui_.admission.selection.confirmed_selection()));
    auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency);
    for (const game::AdmissionAck& ack : replies) {
        session_ui_.panels.on_rename_ack(ack);
        if (!session_) session_ui_.live_story.pending.on_ack(ack);  // #2061: a refused pause / fast mode stops showing
        session_ui_.transition.on_ack(ack);
        if (plt && !session_) {
            if (ack.scheduled()) plt->record_request_scheduled(ack.id, ack.effect_tick);
            else if (ack.refused()) plt->record_request_refused(ack.id);
        }
        if (session_ui_.admission.selection.on_ack(ack, synced))
            session_ui_.orders.set_selection(session_ui_.admission.selection.selection());
        if (track != game::kNoRequestId && ack.id == track) tracked = ack;
    }
    session_ui_.last_submit_frame = session_ui_.admission.selection.pending() ? UINT64_MAX : 0;
    return tracked;
}

game::AdmissionAck App::submit_control(game::ControlRequest ctrl) {
    game::AdmissionAck out;
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if ((!session_ && !live) || (!session_ && live->owner_stopped())) {  // #2060: a stopped owner admits nothing
        out.stage = game::AckStage::Refused;
        out.refusal = game::AdmissionRefusal::NoSession;
        return out;
    }
    const uint64_t mode = session_ ? session_->active_mode_instance() : live->mode_instance();
    const game::AdmissionAck accepted = session_ui_.admission.queue().enqueue_control(
        session_ui_.admission.session_generation, mode, ctrl);
    if (accepted.refused() || !session_) {
        if (!accepted.refused() && live) live->wake_controls();
        return accepted;
    }
    return drain_and_reconcile_admission(accepted.id);
}

game::AdmissionAck App::submit_galactic_special(const game::GalacticSpecialAction& action) {
    const auto panels = galactic_panels();
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if ((!session_ && !live) || (!session_ && live->owner_stopped()))
        return {game::kNoRequestId, game::AckStage::Refused, game::AdmissionRefusal::NoSession};
    if (!panels) return {game::kNoRequestId, game::AckStage::Refused, game::AdmissionRefusal::StaleTarget};
    auto req = game::build_galactic_special_request(*panels, action, session_ui_.admission.session_generation,
                                                    session_ ? session_->active_mode_instance() : live->mode_instance());
    if (!req) {
        ++totals_.refused;
        return {game::kNoRequestId, game::AckStage::Refused, game::AdmissionRefusal::StaleTarget};
    }
    const game::AdmissionAck accepted = session_ui_.admission.queue().enqueue(std::move(*req));
    if (accepted.refused()) {
        ++totals_.refused;
        return accepted;
    }
    if (!session_) {  // #2033: the dedicated owner admits it; its reply arrives with the next reconcile
        live->wake_controls();
        return accepted;
    }
    const game::AdmissionAck out = drain_and_reconcile_admission(accepted.id);
    if (out.refused()) ++totals_.refused;
    capture_galactic_view();
    return out;
}

game::AdmissionAck App::submit_correlated(commands::EventData ev, bool voice,
                                          std::optional<game::StableObjectRef> target,
                                          uint32_t rename_object, std::string rename_name) {
    game::AdmissionAck out;
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if ((!session_ && !live) || (!session_ && live->owner_stopped())) {
        out.stage = game::AckStage::Refused;
        out.refusal = game::AdmissionRefusal::NoSession;
        out.reject_reason = commands::RejectReason::NotScheduled;
        return out;
    }
    if (voice) respond(ev);
    if (screen() == Screen::Battle) battle_overlays_.on_local_order(ev, now_s_);
    const std::string name(ev.def().name);
    std::string detail;
    if (ev.type() == commands::EventType::MoveObjectToObject)
        detail = " (object " + std::to_string(ev.u("object")) + " -> target " + std::to_string(ev.u("target")) + ", player " +
                 std::to_string(local_player()) + ")";
    std::optional<std::vector<uint32_t>> predicted_sel;
    std::optional<std::pair<uint8_t, std::vector<uint32_t>>> assigned;  // #2284: a control group and its new members
#ifdef ALAMO_GAME_HAVE_UI
    const auto pub = screen() == Screen::Battle ? bview_.latest_publication() : nullptr;
    const auto picks = pub ? published_pick_view(*pub) : nullptr;
    predicted_sel = game::predicted_selection(ev, picks.get(), session_ui_.admission.selection);
    if (picks && ev.type() == commands::EventType::ControlGroup && ev.u("assign") != 0) {
        assigned.emplace(static_cast<uint8_t>(ev.u("group") % 10u), session_ui_.orders.selection());
        if (ev.u("add") != 0)
            for (const objects::ObjectId id : control_group(assigned->first)) assigned->second.push_back(static_cast<uint32_t>(id));
    }
#endif
    const uint64_t mode = session_ ? session_->active_mode_instance() : live->mode_instance();
    const game::AdmissionAck accepted =
        screen() == Screen::Galactic
            ? session_ui_.admission.queue().enqueue(game::build_galactic_order_request(
                  galactic_panels().get(), session_ui_.admission.session_generation, mode,
                  std::move(ev), target, rename_object, rename_name))
            : session_ui_.admission.queue().enqueue_command(session_ui_.admission.session_generation,
                                                            mode, std::move(ev), target,
                                                            predicted_sel.value_or(std::vector<uint32_t>{}), rename_object, rename_name);
    if (accepted.refused()) {
        if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency)) plt->record_request_refused(accepted.id);
        log::warnf("input", "submit %s refused: %s%s", name.c_str(), game::admission_refusal_name(accepted.refusal), detail.c_str());
        ++totals_.refused;
        return accepted;
    }
    if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency))
        plt->record_request_enqueued(accepted.id, game::present_latency_now_ns(), frames_);
    if (assigned) session_ui_.admission.selection.on_local_group(accepted.id, assigned->first, std::move(assigned->second));
    if (predicted_sel) {
        // The HUD draws the translator's copy, and the next order goes to this selection. A card, a wing or a hotkey does not
        // set the copy itself, and the reconciler below reports only what differs from its own (#2279).
        session_ui_.orders.set_selection(*predicted_sel);
        session_ui_.admission.selection.on_local_select(accepted.id, std::move(*predicted_sel));
        session_ui_.last_submit_frame = UINT64_MAX;
    }
    if (rename_object != 0) session_ui_.panels.pending_rename_request(accepted.id, rename_object, std::move(rename_name));
    if (!session_) {
        live->wake_controls();
        return accepted;
    }
    out = drain_and_reconcile_admission(accepted.id);
    if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency)) {
        if (out.scheduled()) plt->record_request_scheduled(out.id, out.effect_tick);
        else if (out.refused()) plt->record_request_refused(out.id);
    }
    if (out.refused()) {
        const char* why = out.refusal == game::AdmissionRefusal::SchedulerRejected
                              ? commands::reject_reason_name(out.reject_reason).data()
                              : game::admission_refusal_name(out.refusal);
        log::warnf("input", "submit %s refused: %s%s", name.c_str(), why, detail.c_str());
        ++totals_.refused;
    }
    if (std::getenv("ALAMO_GAME_TRACE")) std::printf("trace: submit %s at tick %" PRIu64 "\n", name.c_str(), session_->host().frame());
    session_ui_.last_submit_frame = session_ui_.admission.selection.pending() ? UINT64_MAX : 0;
    return out;
}

commands::SubmitResult App::submit(commands::EventData ev, bool voice) {
    const game::AdmissionAck ack = submit_correlated(std::move(ev), voice);
    if (ack.scheduled()) return {commands::RejectReason::None, ack.effect_tick, ack.sequence};
    return {ack.reject_reason != commands::RejectReason::None ? ack.reject_reason : commands::RejectReason::NotAllowed, 0, 0};
}

// Commands of this frame (translator, HUD, hotkeys, panels, screens) -> the session. Pause entries toggle the pause
// (a command-stream entry, GameSession::set_paused); a HUD Retreat asks for confirmation first (IDD_RETREAT_DIALOG).
void App::route_commands(std::vector<commands::EventData>& cmds, std::span<const uint8_t> voice) {
    for (size_t ci = 0; ci < cmds.size(); ++ci) {
        commands::EventData& e = cmds[ci];
        if (const auto p = ui::read_pause_event(e)) {
            if (p->pause != pause_requested_now()) toggle_pause();  // #2034: dedicated play too
            continue;
        }
        // GRC 1.1: no fleet orders to a planet whose raw revealed byte is clear (the human hop gate would refuse them):
        // click, drag-to-move and the HUD fleet drag all end here.
        if (screen() == Screen::Galactic &&
            (e.type() == commands::EventType::MoveToObject || e.type() == commands::EventType::MoveObjectToObject)) {
            const auto panels = galactic_panels();
            if (panels && !game::galactic_move_target_revealed(*panels, e.u("target"))) {
                ++totals_.galactic.hidden_moves_dropped;
                continue;
            }
        }
        // STY1 t03 (legacy docs/re/STY1_GENERIC_AUTOSAVE.md §1.2): the local player's HUD retreat press / fleet merge / land-to-space drop
        if (e.type() == commands::EventType::Retreat && screen() == Screen::Battle) session_ui_.story_ui.generic("retreat_clicked");
        if (screen() == Screen::Galactic && e.type() == commands::EventType::FleetManagement) {
            if (e.u("op") == commands::kFleetMerge) session_ui_.story_ui.generic("merge_fleets");
            else if (const auto raised = game::garrison_story_events(e); !raised.empty()) {  // #1822
                for (const std::string_view name : raised) session_ui_.story_ui.generic(name);
            }
            else if (e.u("op") == commands::kFleetLaunch) {
                session_ui_.story_ui.generic("land_to_space");
                session_ui_.story_ui.generic("drag_land_to_space");  // the drop of a land stack on a fleet pane (0x3cf7d0)
            }
        }
        // #806 the local player's Retreat in a battle (sim_gate.hpp route_retreat): trl2 t04 (MCX4_PRES_RE_ANSWERS_2 Q4.2,
        // 0x30d710 -> 0x3408b0) the retreater's second click cancels (the Retreat command with request 0, no dialog);
        // mcx4 t13 (Q4) a refused request plays the local faction's refusal line and opens nothing (the own running
        // retreat past its countdown: silent); else IDD_RETREAT_DIALOG asks first.
        if (e.type() == commands::EventType::Retreat && screen() == Screen::Battle) {
            if (active_spec() && active_spec()->kind == SessionKind::Skirmish) continue;  // #2238: the key follows the button
            const auto rb = sim::live_battle_view(battle());
            game::RetreatState rs;
            bool known = false, land = false;
            if (rb) {
                rs.cancellable = rb->retreat_cancellable(local_player());
                rs.own_retreat_running = rb->retreating_player() == local_player();
                rs.refusal = rb->retreat_refusal(local_player());
                known = true;
                land = !rb->is_space();
            } else if (const auto pub = bview_.latest_publication()) {  // #2043: dedicated play, the published facts
                if (const auto facts = published_order_facts(*pub)) {
                    rs.cancellable = facts->local_retreat_cancellable;
                    rs.own_retreat_running = facts->retreating_player == local_player();
                    rs.refusal = facts->local_retreat_refusal;
                    known = true;
                    land = !facts->space;
                }
            }
            rs.dialog_open = ui_.gui.find(ui::dlg::kRetreat) != nullptr;
            const game::RetreatRoute route = game::route_retreat(rs);
            if (route == game::RetreatRoute::Cancel) {
                submit(commands::ev::retreat(false), ci >= voice.size() || voice[ci] != 0);
                continue;
            }
            if (route == game::RetreatRoute::Refuse && known) {  // Refuse needs rs.refusal, set only from a battle state
                audio_.faction_sfx(GameAudioHost::retreat_refusal_tag(land, rs.refusal));
                continue;
            }
            if (route == game::RetreatRoute::Confirm) {
                info_ui_.screens.show_retreat_confirm();
                continue;
            }
        }
        submit(std::move(e), ci >= voice.size() || voice[ci] != 0);
    }
    cmds.clear();
    // OI host: the Pause hotkey flips its own idea of the state; keep it on the session's (a refused or ignored toggle).
    if (session_ || game::live_session_host_ptr(session_ui_.live_sim)) controls_.hotkeys.set_paused(pause_requested_now());
}

// #803: the HUD actions through game::plan_hud_action - its commands are sent, then its host requests run here.
game::HudActionContext App::hud_action_context(const render::GalacticPanelSnapshot* galactic_panels_snap) {
    game::HudActionContext c;
    c.battle = screen() == Screen::Battle;
    c.galactic = screen() == Screen::Galactic;
    c.space = bview_.space();
    c.view_active = bview_.active();
    c.controls_locked = story_controls_locked();
    c.galactic_camera_locked = session_ui_.presenter.scroll_locked() || session_ui_.presenter.controls_locked();
    c.session = session_ != nullptr || game::live_session_host_ptr(session_ui_.live_sim) != nullptr;  // #2043
    c.pause_requested = pause_requested_now();
    c.panel_preview = session_ui_.panels.preview != 0;
    c.local_player = local_player();
    c.selection = session_ui_.orders.selection();
    if (c.view_active) c.objects = session_ui_.battle.hud.objects(bview_.frame().objects);
    c.galactic_panels = galactic_panels_snap;
    if (!c.galactic_panels) c.galaxy = galaxy();
    return c;
}

void App::handle_hud_actions(const std::vector<ui::HudAction>& acts) {
    const auto gp = galactic_panels();
    for (const ui::HudAction& a : acts) {
        const game::HudActionPlan plan = game::plan_hud_action(a, hud_action_context(gp.get()));
        for (const game::PlannedCommand& pc : plan.commands) submit(pc.event, pc.voice);
        for (const game::HostRequest& r : plan.requests) std::visit([this](const auto& q) { host_request(q); }, r);
    }
}

void App::host_request(const game::host_req::SetSelection& r) { session_ui_.orders.set_selection(r.ids); }
void App::host_request(const game::host_req::SelectPlanet& r) { session_ui_.selected_planet = r.planet; }
void App::host_request(const game::host_req::OpenRename& r) {
    const auto panels = galactic_panels();
    if (!panels) return;
    const auto info = game::galactic_find_object(*panels, r.object);
    auto& p = session_ui_.panels;
    p.rename.open(r.object, r.fleet, p.displayed_object_name(r.object, info ? info->name : std::string_view{}));
}
void App::host_request(const game::host_req::AnswerBattle& r) { answer_battle_prompt(r.auto_resolve); }
void App::host_request(const game::host_req::TogglePause&) { toggle_pause(); }
void App::host_request(const game::host_req::CameraLook& r) {
    if (r.galactic) {
        gview_.camera().set_look_at({r.x, r.y, 0.0f});
    } else {
        bview_.camera().stop_follow();
        session_ui_.battle.observers.clear_follow();
        bview_.camera().set_look_at({r.x, r.y, 0.0f});
    }
}
void App::host_request(const game::host_req::CameraJump& r) {
    session_ui_.battle.observers.clear_follow();
    bview_.camera().jump_to({r.at.x, r.at.y, r.at.z});
}
void App::host_request(const game::host_req::OpenPlanetInfo& r) {  // GALACTIC_DIALOGS §9: the organiser's planet_info -> IDD_PLANET_INFO
    // Single instance: a click while it is open does nothing (the first planet is kept). No pause, no §6.3 gates.
    if (info_ui_.screens.planet_info_open()) return;
    const auto panels = galactic_panels();
    const auto* pe = panels ? panels->planets.find_planet(r.planet) : nullptr;
    if (!pe) return;
    ui::PlanetInfoData d = planet_info_data(*panels, pe->row);
    d.planet = r.planet;
    if (!info_ui_.screens.show_planet_info(d)) control().notes.push_back("planet info dialog missing");
}
void App::host_request(const game::host_req::BeginReinforcement& r) {  // the press on a draggable reserve
    std::optional<sim::LiveBattleReadView> rv;
    take_targeting(session_ui_.battle.targeting.begin_drop(targeting_context(rv), r.reserve));
}
void App::host_request(const game::host_req::BeginTargeting& r) {  // the target is the next world click (TargetingController)
    session_ui_.battle.targeting.begin_ability(ui::HudAction(r.targeting));
}
void App::host_request(const game::host_req::BuildRefused&) {  // a greyed galactic build pad: GUI negative feedback, no command
    audio_.negative_feedback();
    ++totals_.galactic.build_refusals;
}
void App::host_request(const game::host_req::OpenFleetGroupRename& r) { session_ui_.panels.rename.open_fleet_group(r.group, r.name); }
void App::host_request(const game::host_req::SelectWing& r) { select_wing(r.wing, r.add, r.centre_only); }
void App::host_request(const game::host_req::ToggleFleetCohesion&) { toggle_fleet_cohesion(); }
void App::host_request(const game::host_req::ZoomPlanet&) {
    if (session_ui_.selected_planet == 0) return;
    if (!gview_.camera().zoomed()) {
        for (const ui::PickSphere& s : gview_.pick_items())
            if (s.kind == ui::PickKind::Planet && s.id == session_ui_.selected_planet) {
                gview_.camera().zoom_to_planet(s.center, s.radius);
                session_ui_.zoom_planet = s.id;  // L1/S4 wave 1: ZOOM_INTO_PLANET's planet
            }
    } else if (session_ui_.planet_map_open) {
        set_planet_map(false);  // GALACTIC_PLANET_MAP §1.3: zoom out at the close-up only closes the map
    } else {
        gview_.camera().zoom_out();
    }
}
void App::host_request(const game::host_req::ClosePanel& r) {
    for (ui::HudPanel* p : session_ui_.panels.all())
        for (const std::string& n : p->shell_names())
            if (n == r.shell && (session_ || game::live_session_host_ptr(session_ui_.live_sim))) {
                close_special_dialog();  // #2033: dedicated play too
                session_ui_.panels.preview = 0;
            }
}
void App::host_request(const game::host_req::OpenPauseMenu&) {  // the HUD's options button: the in-game menu pauses the sim
    if ((session_ || game::live_session_host_ptr(session_ui_.live_sim)) && !ui_.front.pause_menu_open()) {  // #2041
        menu_.paused = true;
        ui_.front.show_pause_menu();
    }
}
void App::host_request(const game::host_req::MoveToggle& r) { session_ui_.orders.toggle_move_toggle(r.toggle, r.exclusive); }
void App::host_request(const game::host_req::ToggleReinforcementList&) { toggle_reinforcement_list(); }
void App::host_request(const game::host_req::MovieModeButton&) { camera_button(); }
void App::host_request(const game::host_req::BeaconButton&) {
    // #2180: a campaign's battle has no beacons (0x28afb0 [H]). [port] its key does nothing either, as the button.
    if (const SessionSpec* spec = active_spec(); !spec || spec->kind != SessionKind::Skirmish) return;
    std::optional<sim::LiveBattleReadView> rv;
    auto& battle = session_ui_.battle;
    take_targeting(battle.targeting.toggle_beacon(targeting_context(rv), battle.hud.since_beacon(now_s_),
                                                 ui_.tactical_config.beacon_delay_s));
}
void App::host_request(const game::host_req::OpenDroidLog&) { open_holocron(ui::InfoPage::DroidLog); }
void App::host_request(const game::host_req::ToggleObjectives&) { session_ui_.battle.hud.toggle_objectives(); }
void App::host_request(const game::host_req::BombingToggle&) { strike_toggle(game::WorldPick::BombingRun); }
void App::host_request(const game::host_req::BombardToggle&) { strike_toggle(game::WorldPick::Bombardment); }
void App::host_request(const game::host_req::TswPress&) { tsw_press(); }
void App::host_request(const game::host_req::SpaceWeaponToggle&) { space_weapon_toggle(); }
void App::host_request(const game::host_req::TogglePlanetMap&) { set_planet_map(!session_ui_.planet_map_open); }  // GALACTIC_PLANET_MAP §1.1
void App::host_request(const game::host_req::BackOrZoomOut& r) {
    if (session_ui_.planet_map_open) set_planet_map(false);
    else if (r.zoom && gview_.camera().zoomed()) gview_.camera().zoom_out();
}
void App::host_request(const game::host_req::RadarClickDone&) {  // #1048 (see host_req::RadarClickDone)
    const bool map = session_ui_.planet_map_open;
    if (map) set_planet_map(false);  // 0x3ce970
    if (gview_.camera().zoomed() && session_ui_.selected_planet != 0 && session_ui_.selected_planet != session_ui_.zoom_planet)
        for (const ui::PickSphere& s : gview_.pick_items())
            if (s.kind == ui::PickKind::Planet && s.id == session_ui_.selected_planet) {
                gview_.camera().zoom_to_planet(s.center, s.radius);
                gview_.camera().step(1.0e6f);  // instant: settled at once
                session_ui_.zoom_planet = s.id;
            }
    if (map) set_planet_map(true);  // 0x3c5fc0, §1.1
}
void App::host_request(const game::host_req::OpenStorySummary&) { open_story_summary(); }
void App::host_request(const game::host_req::ToggleFastForward&) {
    if (!session_ && !game::live_session_host_ptr(session_ui_.live_sim)) return;
    const bool want = !fast_forward_now();
    const game::AdmissionAck ack = submit_control({game::ControlOpKind::SetFastForward, want, game::SimHold::None});
    if (!admitted(ack)) return;
    if (!session_) {  // #2034 / #2061: shown until the owner reports it (or refuses)
        session_ui_.live_story.pending.submitted(game::ControlOpKind::SetFastForward, ack.id, want);
        session_ui_.live_story.state.fast_forward = want;
    }
    ++totals_.fast_toggles;
}
void App::host_request(const game::host_req::ActivateSpecialFleet& r) { activate_special_fleet(r.fleet, r.planet); }
// P4 host: the panels' answers (SpecialAbility kinds 2 / 4 / 5 / 6 / 7 through the command stream); the preview panel of
// the smoke sends nothing. (#71 t01: the slice pick is IDD_SLICE_DIALOG, ScreenAction::Slice.)
void App::host_request(const game::host_req::BuyBlackMarket& r) { (void)submit_galactic_special(game::GalacticSpecialAction::black_market(r.item)); }
void App::host_request(const game::host_req::Sabotage& r) { (void)submit_galactic_special(game::GalacticSpecialAction::sabotage(r.target)); }
void App::host_request(const game::host_req::Hack&) { (void)submit_galactic_special(game::GalacticSpecialAction::hack()); }
void App::host_request(const game::host_req::Corrupt& r) { (void)submit_galactic_special(game::GalacticSpecialAction::corrupt(r.type)); }

void App::fleet_drag_preview(const ui::View& view, const std::vector<ui::PickSphere>& fleets) {
    // 0x3da30 [H]: while a fleet is dragged, the planet under the cursor (the world pick, else the HUD's hovered planet)
    // gets the path finder's route drawn as grey (128) segments; with no planet there, a dark grey (50) line from the
    // fleet's planet to the cursor's point on the z = 0 plane while that point is closer than MaximumFleetMovementDistance.
    // Over the fleet's own planet, or with no path: nothing. [port] the HUD drag (map stack or organiser fleet, whole
    // fleets only) and the port's world drag of a fleet sphere both show it; over any other HUD component nothing is drawn.
    std::vector<render::GalacticDragLine> lines;
    const auto panels = galactic_panels();
    const ui::GalacticDrag& d = ui_.galactic_hud.drag();
    const ui::ButtonState& lb = controls_.world.button(ui::Button::Left);
    uint32_t fleet = 0, over = 0;
    bool over_hud = false;
    ui::Vec2f cur{};
    if (d.active && d.fleet != 0 && d.unit == 0 && d.fleet_index >= 0) {
        fleet = d.fleet;
        cur = d.cursor_px;
        over = session_ui_.panels.feed->planet_id(d.over_planet);
        over_hud = over == 0 && d.over_component >= 0;
    } else if (lb.dragging && controls_.routed.owner[static_cast<size_t>(ui::Button::Left)] != ui::PointerTarget::Hud) {
        if (const auto from = ui::pick_spheres(fleets, ui::pixel_ray(view, lb.drag.x0, lb.drag.y0));
            from && fleets[*from].owner == local_player()) {
            fleet = fleets[*from].id;
            cur = {static_cast<float>(controls_.world.mouse_x()), static_cast<float>(controls_.world.mouse_y())};
            std::vector<ui::PickSphere> planets;
            for (const ui::PickSphere& s : gview_.pick_items())
                if (s.kind == ui::PickKind::Planet) planets.push_back(s);
            if (const auto at = ui::pick_spheres(planets, ui::pixel_ray(view, controls_.world.mouse_x(), controls_.world.mouse_y()))) over = planets[*at].id;
        }
    }
    const uint32_t origin_id = fleet ? gview_.fleet_planet_id(fleet) : 0;
    const render::GalacticFrame& fr = gview_.frame();
    auto planet_row = [&fr](uint32_t id) -> const render::GalacticPlanetSnap* {
        for (const render::GalacticPlanetSnap& p : fr.planets)
            if (p.id == static_cast<objects::ObjectId>(id) && (p.flags & render::kGalPlanet)) return &p;
        return nullptr;
    };
    const render::GalacticPlanetSnap* origin = origin_id ? planet_row(origin_id) : nullptr;
    if (!panels || !origin || over_hud || over == origin_id) {
        session_ui_.panels.clear_route();
        gview_.set_drag_lines({});
        return;
    }
    if (const render::GalacticPlanetSnap* target = over ? planet_row(over) : nullptr) {
        const auto route = session_ui_.panels.drag_route(*panels, fleet, over, target->row);
        std::vector<alamo::Vec3> at;
        for (const PlanetIndex r : route)
            for (const render::GalacticPlanetSnap& p : fr.planets)
                if (p.row == r) at.push_back(p.position);
        for (size_t i = 0; i + 1 < at.size(); ++i) lines.push_back({at[i], at[i + 1], 128});
    } else {
        session_ui_.panels.clear_route();
        ui::Vec3 hit;
        const float maxd = data_.db.constants().max_fleet_move_distance;
        if (ui::ray_plane_z(ui::screen_ray(view, cur.x, cur.y), 0.0f, hit)) {
            const alamo::Vec3 p = origin->position, q{hit.x, hit.y, 0.0f};
            const float dx = q.x - p.x, dy = q.y - p.y, dz = q.z - p.z;
            if (std::sqrt(dx * dx + dy * dy + dz * dz) < maxd) lines.push_back({p, q, 50});
        }
    }
    gview_.set_drag_lines(std::move(lines));
}

void App::galactic_input() {
    const uint32_t w = targets_.width, h = targets_.height;
    {  // legacy docs/re/P1_CAMERA_INPUT.md §1: the scroll clamp box = the union of the planets' spheres (centre +- radius)
        std::vector<ui::Vec3> centres;
        std::vector<float> half;
        for (const ui::PickSphere& s : gview_.pick_items())
            if (s.kind == ui::PickKind::Planet) {
                centres.push_back(s.center);
                half.push_back(s.radius);
            }
        if (!centres.empty()) gview_.set_camera_bounds(ui::galactic_scroll_box(centres, half));
    }
    gview_.camera().set_scroll_locked(session_ui_.presenter.scroll_locked() || session_ui_.presenter.controls_locked());  // the story's SCROLL_LOCK reward
    // ui4 t04 (GALACTIC_PLANET_MAP §1.3, P1_CAMERA_INPUT §5): the wheel steps galaxy -> close-up -> planet map and back. Up at
    // the settled close-up opens the map; down with the map open only closes it (the camera does not see that notch).
    bool wheel_to_camera = true;
    if (!story_controls_locked() && controls_.world.wheel() < 0.0f && session_ui_.planet_map_open) {
        set_planet_map(false);
        wheel_to_camera = false;
    } else if (!story_controls_locked() && controls_.world.wheel() > 0.0f && !session_ui_.planet_map_open && gview_.camera().zoom_state() == 3) {
        set_planet_map(true);
        wheel_to_camera = false;  // #1526: opening the planet map consumes that wheel notch
    }
    if ((!opt_.hidden || !opt_.smoke.empty()) && wheel_to_camera) gview_.camera().update(controls_.world, ui_.bindings, dt_);
    gview_.camera().step(dt_);
    session_ui_.transition.step(*this, *this);  // #1250
    const uint32_t planet_before_input = session_ui_.selected_planet;  // LOCK_PLANET_SELECTION restores it below
    const ui::CameraParams cp = gview_.camera_params(w, h);
    ui::OrderContext ctx;
    ctx.mode = ui::UiMode::Galactic;
    ctx.local_player = local_player();
    ctx.view = ui::make_view(cp, w, h);
    const std::vector<ui::PickSphere> items = gview_.pick_items();
    // legacy docs/re/P1_CAMERA_INPUT.md §5 wheel up: the hovered planet (or the planet of the hovered fleet) becomes the selected one,
    // then the camera zooms onto the selected planet (the planet panel opens with the zoom).
    if (gview_.camera().take_zoom_in_request() && !story_controls_locked()) {
        if (const auto hov = ui::pick_spheres(items, ui::pixel_ray(ctx.view, controls_.world.mouse_x(), controls_.world.mouse_y()))) {
            const ui::PickSphere& s = items[*hov];
            if (s.kind == ui::PickKind::Planet) session_ui_.selected_planet = s.id;
            else if (const uint32_t at = gview_.fleet_planet_id(s.id); at != 0) session_ui_.selected_planet = at;
        }
        if (session_ui_.selected_planet != 0 && !gview_.camera().zoomed())
            for (const ui::PickSphere& s : items)
                if (s.kind == ui::PickKind::Planet && s.id == session_ui_.selected_planet) {
                    gview_.camera().zoom_to_planet(s.center, s.radius);
                    session_ui_.zoom_planet = s.id;  // L1/S4 wave 1: ZOOM_INTO_PLANET's planet
                }
    }
    // OI host (playtest "fleets can't move between planets") [port]: the click and drag routing is game::galactic_pick
    // (#926): the translator's per-click list, and the drag-to-move from an own fleet onto a revealed planet.
    const ui::ButtonState& lb = controls_.world.button(ui::Button::Left);
    game::GalacticPickInput gp;
    gp.items = items;
    gp.mouse = ui::pixel_ray(ctx.view, controls_.world.mouse_x(), controls_.world.mouse_y());
    gp.drag_from = ui::pixel_ray(ctx.view, lb.drag.x0, lb.drag.y0);
    gp.drag_to = ui::pixel_ray(ctx.view, lb.drag.x1, lb.drag.y1);
    gp.left = lb;
    gp.right = controls_.world.button(ui::Button::Right);
    gp.local_player = ctx.local_player;
    const auto panels = galactic_panels();
    gp.fleet_planet = [this](uint32_t fleet) { return gview_.fleet_planet_id(fleet); };
    gp.move_target = [&panels](uint32_t planet) {
        return !panels || game::galactic_move_target_revealed(*panels, planet);
    };
    const game::GalacticPick pick = game::galactic_pick(gp);
    const std::vector<ui::PickSphere>& fleets_only = pick.fleets;
    ctx.galactic_items = pick.click_items;  // a span: `pick` outlives every use of ctx below
    session_ui_.orders.update(controls_.world, ui_.bindings, ctx);
    auto cmds = game::GalacticPanels::world_orders(session_ui_.orders, pick);
    // Planet selection (a left click on a planet; the fleet organiser opens for it) [port].
    if (controls_.world.button(ui::Button::Left).click) {
        const auto hit = ui::pick_spheres(items, ui::pixel_ray(ctx.view, controls_.world.mouse_x(), controls_.world.mouse_y()));
        if (hit && items[*hit].kind == ui::PickKind::Planet) session_ui_.selected_planet = items[*hit].id;
    }
    // A left click on nothing (legacy docs/re/P1_CAMERA_INPUT.md §5): besides Select{}, the planet selection clears while not zoomed in.
    const bool clicked_nothing = session_ui_.orders.take_planet_deselect();
    if (clicked_nothing && gview_.camera().zoom_state() == 0) session_ui_.selected_planet = 0;
    // #1001 (§1.3, 0x3e49f0; retail capture on #1000 item 3): with the planet map open, a left double click that reaches the
    // world (the black strip beside the shell; the map picture is a HUD component and takes it) closes the map and zooms out
    // to the galaxy.
    if (clicked_nothing && session_ui_.planet_map_open && controls_.world.button(ui::Button::Left).double_click && !story_controls_locked()) {
        set_planet_map(false);
        if (gview_.camera().zoomed()) gview_.camera().zoom_out();
    }
    session_ui_.orders.take_move_acks();  // no ground moves in galactic
    // ui2 t06 (legacy docs/re/STORY_PRESENTATION_REWARDS.md 5.12): while the story locks planet selection a click or a wheel zoom
    // does not change the selected planet; the story's own SELECT_PLANET reward writes it outside this input pass.
    if (session_ui_.presenter.planet_selection_locked()) session_ui_.selected_planet = planet_before_input;
    if (const auto z = session_ui_.orders.take_planet_zoom())
        for (const ui::PickSphere& s : items)
            if (s.id == *z) {
                gview_.camera().zoom_to_planet(s.center, s.radius);
                session_ui_.zoom_planet = s.id;  // L1/S4 wave 1: ZOOM_INTO_PLANET's planet
            }
    // #1022 (0x3d5050 from the zoom in, 0x3e4660 / 0x3e49f0 [H]): a zoom into a planet merges the local player's slot-0
    // fleets there into the first one. [port] Retail also runs it on a close-up orbit-button drag or move (0x2f6c30,
    // 0x3d1490 / 0x3d02e0); not here.
    if (!gview_.camera().zoomed()) {
        session_ui_.consolidated_zoom = 0;
    } else if (session_ui_.zoom_planet != 0 && session_ui_.zoom_planet != session_ui_.consolidated_zoom) {
        session_ui_.consolidated_zoom = session_ui_.zoom_planet;
        if (panels)
            for (commands::EventData& e : game::galactic_slot0_consolidation(*panels, local_player(), session_ui_.zoom_planet))
                cmds.push_back(std::move(e));
    }
    std::vector<ui::HotkeyEvent> hk;
    controls_.hotkeys.set_keys_swallowed(story_keys_swallowed());  // #1056: Lock_Controls eats the keys (0x44b3a0)
    controls_.hotkeys.update(controls_.world, ui_.hotkeys, session_ui_.orders.selection(), now_s_, cmds, hk);
    std::vector<ui::HudAction> acts;
    {
        const size_t before = cmds.size();
        story_forced_clicks();  // FORCE_CLICK_GUI
        ui_.galactic_hud.update_input(controls_.routed, controls_.world.shift(), controls_.world.ctrl(), now_s_, cmds, &acts);
        const auto cue = session_ui_.panels.drag_cue(ui_.galactic_hud.drag().active, cmds.size() > before);
        if (cue == game::GalacticPanels::DragCue::Start) audio_.ui("GUI_Drag_Fleet");
        if (cue == game::GalacticPanels::DragCue::Drop) audio_.ui("GUI_Drop_Fleet");
    }
    fleet_drag_preview(ctx.view, fleets_only);
    // L1/S4 wave 1 / #1524: STORY_CLICK_GUI from non-forced player clicks on non-disabled HUD components.
    {
        std::vector<std::string_view> clicks;
        ui::collect_story_gui_clicks(controls_.routed.hud, ui_.components, ui_.galactic_hud.buttons(), clicks);
        for (std::string_view name : clicks) session_ui_.story_ui.click_gui(name);
    }
    // The galactic shell panels and the hero roster (FIXPASS_GALACTIC §2.2: a good slot's click focuses the hero's
    // planet, a double click zooms; hover gives Mouse_Over_SFX, the tooltip and the encyclopedia pop-up).
    for (ui::HudPanel* p : session_ui_.panels.all())
        if (p->open()) p->update_input(controls_.routed, controls_.world.shift(), controls_.world.ctrl(), now_s_, &acts, controls_.world.wheel());
    for (const ui::HotkeyEvent& e : hk) {
        // FIXPASS_GALACTIC §4.2 (capture C2): the advisor key (Numpad -) opens the Droid Log, as the dome and "?" do.
        if (e.slot == ui::hk::kHolocron || e.slot == ui::hk::kDroidAdvisor) open_holocron(ui::InfoPage::DroidLog);
        if (e.slot == ui::hk::kQuickSave || e.slot == ui::hk::kQuickLoad || e.slot == ui::hk::kScreenshot) interface_hotkey(e.slot);
        if (e.slot == ui::hk::kCameraHome && !story_controls_locked()) galactic_home();  // #295 [port] locked as HeroFocusPlanet
    }
    handle_hud_actions(acts);
    route_commands(cmds);
}

const ui::WorldPickTests* App::world_pick_tests() {
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    // #1916 (07): pick against immutable PublishedPickView using the displayed interpolated poses when available
    // (#2043: before the live-mode test, so dedicated play, without a tactical mode here, picks too).
    if (const auto pub = bview_.latest_publication()) {
        if (const auto pv = published_pick_view(*pub)) {
            const auto poses = displayed_poses_from_objects(bview_.frame().objects);
            session_ui_.battle.pick_tests = game::displayed_pick_tests(pv, poses);
            return &session_ui_.battle.pick_tests;
        }
    }
    if (!tm) return nullptr;
    if (controls_.pick_spheres.size() != data_.types.size()) controls_.pick_spheres = game::mouse_spheres(data_.types);
    const game::GameSession* gs = session_.get();
    const sim::TacticalBattle* tb = session_->battle();
    session_ui_.battle.pick_tests = game::tactical_pick_tests(
        *tm, tb ? std::make_shared<sim::LiveBattleReadView>(*tb) : nullptr, controls_.pick_spheres,
        [gs](objects::ObjectId id) { return gs->script_hidden(id); }, local_player());  // q6 t19 §10.3
    return &session_ui_.battle.pick_tests;
}

void App::focus_selection(bool frame_distance) {
    if (!bview_.active()) return;
    const std::vector<uint32_t> sel = session_ui_.orders.selection();
    if (sel.empty()) return;
    const auto sphere = game::BattleObservers::focus_sphere(sel, bview_.frame().objects,
                                                         [this](auto type) { return bview_.type_radius(type); });
    if (!sphere.valid()) return;
    std::optional<float> dist;
    if (frame_distance) {
        const uint32_t w = targets_.width ? targets_.width : 1280u;
        const uint32_t h = targets_.height ? targets_.height : 720u;
        const float aspect = static_cast<float>(w) / static_cast<float>(h);
        const ui::CameraParams cp = bview_.camera_params(w, h);
        const ui::TacticalCameraController& cam = bview_.camera();
        dist = ui::frame_sphere_distance(sphere.radius, cp.fov_x, aspect, cam.strategic_distance_min(), cam.strategic_distance_max());
    }
    session_ui_.battle.observers.follow(sel);
    bview_.camera().start_follow(sphere.center, dist);
}

void App::battle_input() {
    if (bench_live_battle()) return;
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    const auto pub = bview_.latest_publication();
    const auto pv = (!tm && pub) ? published_pick_view(*pub) : nullptr;
    if ((!tm && !pv) || !bview_.active()) return;
    const uint32_t w = targets_.width, h = targets_.height;
    if (cine().focus_selection_requested) {
        cine().focus_selection_requested = false;
        if (!story_controls_locked()) focus_selection(true);
    }
    auto& observers = session_ui_.battle.observers;
    observers.update_follow(bview_.camera(), bview_.frame().objects, [this](auto type) { return bview_.type_radius(type); });
    bview_.camera().set_scroll_locked(session_ui_.presenter.scroll_locked() || session_ui_.presenter.controls_locked());  // the story's SCROLL_LOCK reward
    if (!opt_.hidden || !opt_.smoke.empty()) bview_.camera().update(controls_.world, ui_.bindings, dt_);
    if (!bview_.camera().following()) observers.clear_follow();
    bview_.camera().bound_look_at(static_cast<float>(w) / static_cast<float>(std::max(1u, h)));  // #297 (0x2d0df0)
    const ui::CameraParams cp = bview_.camera_params(w, h);
    ui::OrderContext ctx;
    ctx.mode = bview_.space() ? ui::UiMode::Space : ui::UiMode::Land;
    ctx.local_player = local_player();
    ctx.view = ui::make_view(cp, w, h);
    if (!bview_.space() && bview_.scene()) {
        const terrain::MapData* m = &bview_.scene()->map();
        ctx.ground_height = [m](float x, float y) { return m->terrain.sample_height(x, y); };
    }
    const bool world_blocked = story_.linked().input_blocked();
    if (controls_.world.key_pressed(ui::vk::kEscape) && controls_.routed.keys_to_world) cancel_picks();
    std::optional<sim::LiveBattleReadView> pick_view;
    const auto pick_ctx = targeting_context(pick_view);
    const auto pick_click_v = game::pick_click(controls_.world.button(ui::Button::Left).click, controls_.world.button(ui::Button::Right).click, controls_.world.button(ui::Button::Right).in_double_press);
    game::TargetingInput pick_input{ui::pixel_ray(ctx.view, controls_.world.mouse_x(), controls_.world.mouse_y()), pick_click_v, ctx.ground_height, world_blocked};
    const auto& left = controls_.target.button(ui::Button::Left);
    const uint32_t reserve = ui_.tactical_hud.dragged_reinforcement();
    if (reserve && left.released && reserve == session_ui_.battle.targeting.picks().reinforcement_unit()) {
        const bool blocked = !controls_.world.frame().mouse_inside || ui_.gui.has_focus() || over_tactical_ui();
        pick_input.released_reserve = reserve;
        if (blocked || !left.drag_ended) pick_input.click = game::PickClick::Cancel;
    }
    game::BattleInputQueries reads;
    auto& queries = reads.target;
    queries.aim = [this] { return space_aim(false); };
    queries.has_move_sfx = [this](uint32_t type) {
        return type < data_.types.size() && !data_.types.get_string(static_cast<objects::TypeIndex>(type), "SFXEvent_Fleet_Move").empty();
    };
    queries.good = hud_consts_.reinforcement_overlay_good;
    queries.bad = hud_consts_.reinforcement_overlay_bad;
    reads.reticle = [&] { return battle_reticle(ctx); };
    const auto* sb = pick_ctx.view;
    if (tm) {
        ctx.trees = &tm->trees();
        ctx.pick_tests = world_pick_tests();
        if (const int32_t me = local_player(); me >= 0)
            ctx.hostile = [this, me](int32_t owner) { return owner >= 0 && owner != me && hostile(me, owner); };
        const objects::ObjectStore* st = &tm->primary();
        ctx.type_of = [st](uint32_t id) {
            const objects::ObjectHandle hh = st->find(static_cast<objects::ObjectId>(id));
            return st->exists(hh) ? static_cast<uint32_t>(st->type(hh)) : 0xFFFFFFFFu;
        };
        ctx.not_really_selectable = [this, type_of = ctx.type_of](uint32_t id) {
            const uint32_t t = type_of(id);
            return t < ui_.hud_types.size() && ui_.hud_types[t].not_really_selectable;
        };
        if (const sim::TacticalBattle* tb = session_->battle())
            ctx.squad = [tb, st](uint32_t id, std::vector<uint32_t>& members) {
                const sim::LiveBattleReadView rv(*tb);
                const objects::ObjectId c = rv.container_of(static_cast<objects::ObjectId>(id));
                if (c == objects::kNoObjectId) return;
                for (const objects::ObjectId m : rv.members_of(c))
                    if (m > 0 && m != objects::kNoObjectId && st->exists(st->find(m))) members.push_back(static_cast<uint32_t>(m));
                if (!members.empty() && std::find(members.begin(), members.end(), id) == members.end()) members.push_back(id);
            };
        queries.position = [st](objects::ObjectId user) -> std::optional<Vec3> {
            const auto h = st->find(user);
            if (!st->alive(h)) return std::nullopt;
            const auto p = st->position(h);
            return Vec3{p.x, p.y, p.z};
        };
        queries.pick_target = [&] {
            tactical::QueryContext qc;
            const auto hit = ui::pick_world(tm->trees().all(), ctx.view, pick_input.ray, tactical::kSkipDead, qc, ctx.pick_tests);
            return hit ? hit->id : commands::kNoObject;
        };
        queries.can_target = [sb, tm](objects::ObjectId source, objects::ObjectId target) { return sb->sw_can_target(*tm, source, target); };
        queries.drop_ok = [this, sb, tm](objects::ObjectId key, float x, float y) { return sb->reinforce_point_ok(*tm, local_player(), key, x, y); };
        queries.drop_half_size = [this, sb](uint32_t type, float x, float y) {
            const auto lay = sim::land_drop_layout(sb->land_drop_shape(type), x, y, sb->player_drop_yaw(local_player()));
            return lay.ok ? std::max(lay.half_x, lay.half_y) : 0.0f;
        };
        const int32_t player = local_player();
        reads.setup = sb && !bview_.space() && sb->fog_setup_phase() && sb->has_fog();
        reads.grab = [tm, sb, player](uint32_t unit) -> std::optional<game::SetupDrag> {
            const auto id = static_cast<objects::ObjectId>(unit);
            const auto& store = tm->primary();
            const auto handle = store.find(id);
            if (!store.alive(handle) || store.owner(handle) != player || !sb->has_movement(id)) return std::nullopt;
            const auto pos = store.position(handle);
            const auto facing = store.facing(handle);
            return game::SetupDrag{unit, 0, 0, pos.x, pos.y, pos.z, game::facing_degrees(facing.x, facing.y)};
        };
        reads.alive = [tm](uint32_t unit) { return tm->primary().alive(tm->primary().find(static_cast<objects::ObjectId>(unit))); };
        reads.clear = [tm, sb, player](uint32_t unit, float x, float y) {
            return game::setup_drag_valid(sb->fog_grid(player), x, y) && sb->setup_drop_clear(*tm, static_cast<objects::ObjectId>(unit), x, y);
        };
        reads.sell = [tm, sb, player](uint32_t unit) {
            return sb && sb->sell_refund(tm->primary(), static_cast<uint8_t>(player), static_cast<objects::ObjectId>(unit));
        };
#ifdef ALAMO_UI_HAVE_ABILITIES
        reads.palette = [tm, sb, player](uint32_t unit) {
            const auto handle = tm->primary().find(static_cast<objects::ObjectId>(unit));
            if (!sb || !tm->primary().alive(handle) || tm->primary().owner(handle) != player) return false;
            ui::SelectedGroup group;
            group.ids = {unit};
            std::vector<ui::HudAbility> abilities;
            ui::group_abilities([sb](int32_t id, uint8_t type) {
                return sb->ability_display(id, type);
            }, group, abilities);
            return !abilities.empty();
        };
#endif
    } else {
        auto poses = std::make_shared<std::vector<game::DisplayedPose>>(displayed_poses_from_objects(bview_.frame().objects));
        game::populate_published_battle_input(pv, std::move(poses), pick_input.ray, bview_.space(), local_player(), pick_ctx.fog_visible, pick_ctx.passable_at, ctx, reads);
    }
    const bool hud_press = controls_.routed.owner[static_cast<size_t>(ui::Button::Left)] == ui::PointerTarget::Hud;
    auto& hud = session_ui_.battle.hud;
    auto result = hud.input.route({controls_.world, controls_.target, ui_.bindings, ctx, pick_ctx, pick_input, hud_press},
                                  reads, session_ui_.battle.targeting, session_ui_.orders);
    auto& cmds = result.commands;
    auto& voice = result.voice;
    const auto& pick_result = result.pick;
    take_targeting(pick_result);
    if (pick_result.dropped) ++totals_.tactical.reinforce_drops;
    if (pick_result.beacon) {
        observers.radar_events.add(radar_.settings, "Default_Beacon_Placement", pick_result.beacon->x, pick_result.beacon->y);
        hud.placed_beacon(now_s_);
    }
    battle_overlays_.setup_tint(hud.input.dragged(), hud.input.valid(), hud_consts_, now_s_);
    if (result.sell) observers.sell(*result.sell);
    if (result.palette)
        observers.palette(result.palette, {static_cast<float>(controls_.world.mouse_x()), static_cast<float>(controls_.world.mouse_y())});
    const bool preview = tm && pick_view && session_ && session_->spec().fleet_groups && sb->fleet_groups_enabled();
    if (tm)
        observers.preview(pick_ctx.view, *tm, local_player(), session_ui_.orders.selection(),
                          preview ? session_ui_.orders.move_aim(controls_.world, ctx) : std::nullopt);
    for (const auto& ack : result.acks) move_ack(ack);
    if (result.repair) {
        ++totals_.tactical.reticle_orders;
        // mcx4 t13 (MCX4_T13_RE_ANSWERS, cursor action 0x41f70 [H]): play the local faction's line once.
        audio_.faction_sfx("SFXEvent_HUD_Repairing");  // ledger: consumes Faction.SFXEvent_HUD_Repairing
    }
    if (result.reticle) {
        const auto& ref = *result.reticle;
        observers.flash(ref.ship, ref.index, now_s_);
        ++totals_.tactical.reticle_orders;
    }
    ui_.debug_hud_hit(true, controls_.world.mouse_x(), controls_.world.mouse_y());
    std::vector<ui::HotkeyEvent> hk;
    {  // [port] fleet groups: the lock hotkey locks unless every fleet group of the selection is locked already
        const sim::CampaignBattles* cb = session_ ? session_->battles() : nullptr;
        const auto tb = sim::live_battle_view(cb ? cb->battle() : nullptr);
        const bool on = session_ && session_->spec().fleet_groups && tb && tb->fleet_groups_enabled();
        bool any = false, all_locked = true;
        if (on)
            for (const uint32_t id : session_ui_.orders.selection())
                if (const sim::FleetGroup* g = tb->fleet_group_of(static_cast<objects::ObjectId>(id))) {
                    any = true;
                    all_locked = all_locked && g->locked;
                }
        const bool dedicated_on = !session_ && dedicated_fleet_groups(any, all_locked);  // #2069
        controls_.hotkeys.set_fleet_groups(on || dedicated_on, any && all_locked);
    }
    controls_.hotkeys.set_keys_swallowed(story_keys_swallowed());  // #1056: Lock_Controls eats the keys (0x44b3a0)
    controls_.hotkeys.update(controls_.world, ui_.hotkeys, session_ui_.orders.selection(), now_s_, cmds, hk);
    // Camera hotkeys (P1): group / selection focus points from the battle snapshot; Centre / Home are the camera's own
    // (#47 t11: the box centre or origin, the home look-at saved at battle setup).
    const render::InterpolatedFrame& fr = bview_.frame();
    auto centroid = [&fr](const std::function<bool(const render::SnapshotObject&)>& want) -> std::optional<ui::Vec3> {
        double x = 0, y = 0;
        uint32_t n = 0;
        for (const render::SnapshotObject& o : fr.objects)
            if (want(o)) {
                x += o.position.x;
                y += o.position.y;
                ++n;
            }
        if (!n) return std::nullopt;
        return ui::Vec3{static_cast<float>(x / n), static_cast<float>(y / n), 0.0f};
    };
    ui::CameraFocus focus;
    const std::vector<uint32_t> sel = session_ui_.orders.selection();
    focus.selection = [&] { return centroid([&](const render::SnapshotObject& o) { return std::binary_search(sel.begin(), sel.end(), static_cast<uint32_t>(o.id)); }); };
    focus.space = bview_.space();
    focus.group = [&](int8_t g) -> std::optional<ui::Vec3> {
        if (g < 0 || g > 9) return std::nullopt;
        const std::vector<objects::ObjectId> ids = control_group(static_cast<uint8_t>(g));
        return centroid([&ids](const render::SnapshotObject& o) { return std::binary_search(ids.begin(), ids.end(), o.id); });
    };
    // #462 (docs/re/TACTICAL_HOTKEYS.md slot 76 [H]): no Overview while the battle cam runs.
    if (cine().cam.active()) {
        std::erase_if(hk, [](const ui::HotkeyEvent& e) { return e.slot == ui::hk::kTacticalOverview; });
        // #66 (docs/re/FRAME_EFFECTS.md): while the cam runs the mode update leaves the overview with the cross-fade
        // (0x3bad20 / 0x4d9110 -> 0x2ce9c0(cam, 1) [H]).
        if (bview_.camera().overview_level() > 0) bview_.camera().set_overview(0);
    }
    ui::apply_camera_hotkeys(hk, bview_.camera(), focus);
    // #430 (docs/re/TACTICAL_HOTKEYS.md, 0x2cbd00 [H]): the CameraTether key keeps the camera on the object that was
    // first in the selection at the press [M: what the camera does with the target]; the tether ends when it is gone.
    if (const auto c = observers.tether([&](uint32_t id) {
            return centroid([id](const render::SnapshotObject& o) { return static_cast<uint32_t>(o.id) == id; });
        })) bview_.camera().set_look_at(*c);
    std::vector<ui::HudAction> acts;
    const game::BattleHudFrame hud_frame{
        controls_.world, controls_.routed, ui_.hotkeys, hk, now_s_,
        [&] { tactical_hotkeys(hk, cmds, acts); },
        [this] { return !menu_.paused && !story_keys_swallowed(); },
        [this](const game::WingHotkeyTrigger& trigger) { select_wing(trigger.wing, trigger.add, trigger.centre_only); },
        [this](uint16_t slot) {
            if (slot == ui::hk::kSuperWeapon) {  // 0x63f00 case 0x16
                if (bview_.space()) space_weapon_toggle(true);
                else if (bombing_run_ready()) strike_toggle(game::WorldPick::BombingRun);
            } else if (slot == ui::hk::kDroidAdvisor) open_holocron(ui::InfoPage::DroidLog);
            else if (slot == ui::hk::kFleetCohesion) toggle_fleet_cohesion();
        },
        [this] { story_forced_clicks(); }};
    const auto range = game::BattleInput::finish(hud_frame, session_ui_.orders, ui_.tactical_hud, cmds, acts);
    const size_t cmds_before = range.commands_begin, acts_before = range.actions_begin;
    for (const auto& ack : ui_.tactical_hud.take_move_acks()) move_ack(ack);
    if (range.sold) observers.sell(0);  // #477 no second sale
    {  // mcx4 t13 (MCX4_T13_RE_ANSWERS "Unit_Ability.SFXEvent_GUI_Unit_Ability_Activated family", 0x307190): the HUD
       // ability button's line, by the first user's record: a toggle click -> _Activated / _Deactivated, a targeted
       // ability -> _Activated when targeting starts.
        const sim::GameMode* tt = session_ ? session_->host().modes().top_tactical() : nullptr;
        const objects::ObjectStore* ab_store = tt ? &tt->primary() : nullptr;
        auto type_of = [&](uint32_t id) {
            if (!ab_store) {  // #2069: dedicated play, the drawn unit's type
                for (const render::SnapshotObject& o : bview_.frame().objects)
                    if (o.id == static_cast<objects::ObjectId>(id)) return o.type;
                return objects::kNone;
            }
            const objects::ObjectHandle h = ab_store->find(static_cast<objects::ObjectId>(id));
            return ab_store->alive(h) ? ab_store->type(h) : objects::kNone;
        };
        for (size_t i = cmds_before; i < cmds.size(); ++i)
            if (cmds[i].type() == commands::EventType::SetUnitAbilityMode && cmds[i].u("play_response") != 0)
                if (const std::vector<uint32_t> u = cmds[i].ids("units"); !u.empty())
                    audio_.ability_button_line(data_.types, type_of(u.front()), static_cast<uint8_t>(cmds[i].u("ability")), cmds[i].u("on") != 0);
        for (size_t i = acts_before; i < acts.size(); ++i)
            if (const auto* t = acts[i].as<ui::hud_act::BeginAbilityTargeting>(); t && !t->users.empty())
                audio_.ability_button_line(data_.types, type_of(t->users.front()), t->ability_type, true);
    }
    // L1/S4 wave 1 (tactical): STORY_CLICK_GUI to the tactical plot set - the galactic rule (left click on a component that
    // is not disabled, name = its CommandBarComponents name: b_reinforcement, b_special_weapon, ...) on the tactical HUD.
    session_ui_.story_ui.set_battle(tactical_story());
    if (session_ui_.story_ui.battle()) {
        std::vector<std::string_view> clicks;
        ui::collect_story_gui_clicks(controls_.routed.hud, ui_.components, ui_.tactical_hud.buttons(), clicks);
        for (std::string_view name : clicks) session_ui_.story_ui.click_gui(name);
    }
    if (session_ui_.panels.heroes.open()) session_ui_.panels.heroes.update_input(controls_.routed, controls_.world.shift(), controls_.world.ctrl(), now_s_, &acts);
    handle_hud_actions(acts);
    queue_default_autofire(cmds);  // IDC_ABILITIES_DEFAULT_TO_AUTOFIRE
    voice.resize(cmds.size(), 1);
    route_commands(cmds, voice);
}

// #718 0x2f4e90 [H]: the first press of the battle latches the switch (HUD +0x2040) and, when the switch's animation ends
// ([port] at once: the animation and its end callback 0x2f4f30 are not played), 0x2f4f30 takes the battle's first TSW;
// when it is the local player's, 0x42b8d0: the planet gate (0x42a720) failing plays the GUI negative SFX ([port] once,
// the original plays it in 0x42b8d0 and again in its caller); state 4 sends command 38 op 2 (Fire) and plays the type's
// TSW_SFXEvent_GUI_Bttton_Press, 2D; any other state the negative SFX. [port] retail's state 0 with a target found
// (0x42a330) sends op 1 instead; the port's TSW is in state 0 only before its first service and once spent, and its sim
// refuses op 1, so the press takes the refusal path there.
void App::tsw_press() {
    if (session_ui_.battle.tsw_pressed) return;
    session_ui_.battle.tsw_pressed = true;
    if (!session_) return dedicated_tsw_press();  // #2069
    const auto b = sim::live_battle_view(battle());
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    if (!b || !tm) return;
    const objects::ObjectId tsw = b->first_tsw();
    if (tsw == objects::kNoObjectId) return;
    const objects::ObjectHandle h = tm->primary().find(tsw);
    if (!tm->primary().alive(h) || tm->primary().owner(h) != local_player()) return;
    if (!b->tsw_planet_ok() || b->tsw_state(tsw) != tactical::abilities::kTswReady) {
        audio_.negative_feedback();
        return;
    }
    commands::EventData ev(commands::EventType::TacticalSuperWeapon);
    ev.set("weapon", static_cast<uint32_t>(tsw)).set("op", 2);
    submit(std::move(ev), false);
    audio_.ui(data_.types.get_string(tm->primary().type(h), "TSW_SFXEvent_GUI_Bttton_Press"));
}

void App::move_ack(const ui::MoveAck& a) {
    ++totals_.tactical.move_acks;
    if (a.kill_nearest_move_ack() && bview_.kill_nearest_move_ack(a.point)) ++totals_.tactical.move_ack_kills;
    const auto& config = ui_.tactical_config;
    const ui::AckEffect fx = a.effect();
    if (bview_.spawn_move_ack(config.ack_fx[static_cast<size_t>(fx)], a.point, a.space ? config.ack_scale_space : config.ack_scale_land,
                              fx == ui::AckEffect::Move))
        ++totals_.tactical.move_acks_drawn;
    if (a.remove_click_radar()) {
        const std::string& click = config.ack_radar[static_cast<size_t>(ui::AckRadar::Click)];
        std::vector<uint32_t> gone;
        for (const ui::RadarEvent& e : session_ui_.battle.observers.radar_events.items())
            if (!e.marker && !click.empty() && ascii_iequals(e.type, click)) gone.push_back(e.id);  // #479: not the unnamed pings
        for (const uint32_t id : gone) session_ui_.battle.observers.radar_events.remove(id);
    }
    const std::string& radar = config.ack_radar[static_cast<size_t>(a.radar())];
    if (!radar.empty()) session_ui_.battle.observers.radar_events.add(radar_.settings, radar, a.point.x, a.point.y);
}

ui::CameraTuning App::option_tuning(ui::CameraTuning t) const {
    if (!live_input()) return t;  // smoke / replay runs: the defaults (machine and profile independent)
    t.mode = menu_.options.camera.tactical_camera_mode;
    t.chord_orbit = menu_.options.camera.chord_orbit;
    t.scroll_speed_option = ui::scroll_speed_option_from_slider(menu_.options.gameplay.scroll_speed);  // IDC_SCROLL_SPEED_SLIDER
    t.windowed = windowed();  // Options > Video > Windowed (edge scrolling, P1_CAMERA_INPUT)
    t.absolute_scrolling = menu_.options.gameplay.absolute_scroll;
    t.right_button_scroll = menu_.options.gameplay.right_button_scroll;
    // Under Current Controls retail Gameplay Options owns Both Mouse Buttons Rotate; under Tactical 360 Camera and Controls
    // owns LMB + RMB chord orbit cleanly so the two dialogs never conflict.
    t.both_buttons_rotate = t.mode == ui::TacticalCameraMode::Tactical360 ? false : menu_.options.gameplay.both_buttons_rotate;
    t.alternate_mouse = menu_.options.gameplay.alternate_mouse;  // #469: the camera half of IDC_ALTERNATE_MOUSE_CONTROLS
    return ui::mode_tuning(t);  // #1185: Classic Retail clamps the rotation
}

void App::apply_camera_tuning() {
    gview_.camera().set_tuning(option_tuning(gview_.camera().tuning()));
    if (bview_.active()) bview_.camera().set_tuning(option_tuning(bview_.camera().tuning()));
}
void App::apply_tooltip_config() {
    info_ui_.config.delay_tooltips = menu_.options.gameplay.delay_tooltips;  // IDC_DELAY_TOOLTIPS -> Long_Encyclopedia_Delay
    session_ui_.set_tooltip_config(info_ui_.config);
    // The same GameConstants delays (Tooltip_Delay, ...) for the component tooltips of both HUDs and the shell panels.
    ui_.galactic_hud.set_tooltip_config(info_ui_.config);
    ui_.tactical_hud.set_tooltip_config(info_ui_.config);
}
void App::run_pending_menu_action() {
    menu_.run_pending([this](const ui::MenuAction& action) {
        if (action.kind == ui::MenuAction::Kind::LoadGame && !info_ui_.screens.message_dialog().empty())
            info_ui_.screens.close(info_ui_.screens.message_dialog());
        handle_menu_actions({action});
    });
}

void App::handle_menu_actions(const std::vector<ui::MenuAction>& acts) {
    using K = ui::MenuAction::Kind;
    for (const ui::MenuAction& a : acts) {
        std::printf("menu: %s %s %s\n", ui::menu_action_name(a.kind), a.campaign.c_str(), a.map.c_str());
        switch (a.kind) {
            case K::ShowCredits: show_credits(); break;  // ui1 t03
            case K::StartTutorial:  // a tutorial is a campaign of the tutorial set (CampaignSetInfo), started the same way
            case K::StartCampaign: {
                if (menu_.defer(a)) break;  // show the progress bar for a frame first
                SessionChoice c;  // built by make_session_spec (human conflicts ask Fight / Auto-resolve / Retreat)
                c.kind = GameKind::Campaign;
                c.campaign = a.campaign;
                c.faction = a.faction;
                c.difficulty = a.difficulty;
                c.game_options = game::CampaignOptionsPage::session_options(a.game_options);  // ui1 t06
                if (!start_session(make_session_spec(c, session_options()))) {
                    control().notes.push_back("campaign " + a.campaign + " did not start");
                    open_main_menu();
                }
                break;
            }
            case K::StartSkirmish: {
                SessionChoice c;  // built by make_session_spec
                c.kind = GameKind::Skirmish;
                c.map = a.map;
                // an unnamed slot takes the data's default (game::default_skirmish_faction: Is_Playable factions in
                // FactionFiles.xml order), not a base-game name.
                c.skirmish.human_faction = a.factions.size() > 0 ? a.factions[0] : std::string{};
                c.skirmish.ai_faction = a.factions.size() > 1 ? a.factions[1] : std::string{};
                if (c.skirmish.human_faction.empty()) c.skirmish.human_faction = game::default_skirmish_faction(data_.rules, false);
                if (c.skirmish.ai_faction.empty() || ascii_iequals(c.skirmish.ai_faction, c.skirmish.human_faction))  // [port] the AI needs a hostile faction
                    c.skirmish.ai_faction = game::default_skirmish_faction(data_.rules, true, c.skirmish.human_faction);
                for (const int32_t col : a.colors) c.skirmish.colors.push_back(static_cast<uint8_t>(std::clamp(col, 0, 8)));
                // modc t47 (SKIRMISH_SETUP §2.8): the local slot's faction and colour open the next staging dialog (kept in
                // the options profile; retail's profile keeps both when the player changes them).
                if (!a.factions.empty() && !a.factions[0].empty()) menu_.options.skirmish.faction = a.factions[0];
                if (!a.colors.empty()) menu_.options.skirmish.colour = std::clamp(a.colors[0], 0, 8);
                save_game_options();
                // the opened slots 2.. (ui1 t07 staging rows, up to the map's 8 starts) are AI players with their
                // own faction ("" = the data's default AI faction), team and difficulty.
                for (size_t k = 2; k < a.factions.size() && k < 8; ++k) c.skirmish.extra_slots.push_back({a.factions[k], {}, {}});
                for (const int32_t t : a.teams) c.skirmish.teams.push_back(std::max(-1, t - 1));  // IDC_PLAYER_TEAM_n is 1-based
                for (const int32_t d : a.difficulties) c.skirmish.difficulties.push_back(std::clamp(d, 0, 2));
                c.skirmish.control_points = a.game_type == ui::kSkirmishGameControl;  // ccpgt t02
                // the AI slot's difficulty (TEXT_EASY / MEDIUM / HARD_AI_PLAYER) drives the AI players' difficulty.
                c.difficulty = a.difficulty;  // clamped by make_session_spec
                // the skirmish options dialog (never accepted: GameSession takes the MP_Default_* values).
                c.skirmish_options = game::SkirmishOptionsPage::battle_options(a.skirmish_options);  // ref6 t04
                open_buy_units(make_session_spec(c, session_options()));  // the skirmish starts from the buy-units screen
                break;
            }
            case K::ApplyCamera:  // [port: Gabriel] FOV settings + queue modifier
                menu_.options.accept_camera(a.camera);
                controls_.router.reset();
                apply_camera_page();
                save_game_options();  // ui1 t02
                break;
            case K::KeybindingsChanged:  // the keyboard dialogs edited ui_.hotkeys; bindings follow, kept between runs
                sync_control_bindings(ui_.hotkeys, menu_.options.camera, ui_.bindings);
                save_game_options();
                break;
            case K::ApplyGameplay: {  // HUD_GAPS §2.2: IDC_DELAY_TOOLTIPS -> Long_Encyclopedia_Delay
                const bool difficulty_changed = menu_.options.accept_gameplay(a.gameplay);
                // skm2 t01 (SKIRMISH_SETUP 1.1): the Accept sets every AI player's difficulty in the running game (a command;
                // retail 0xa0f30 -> 0x28d760 on every Accept). [port] only when the radio changed: the dialog fills it from the
                // saved preference, not from the game's difficulty (the retail fill 0x9f320 is not read), so an Accept that
                // leaves it alone must not reset per-slot or campaign difficulties.
                if (session_ && live_input() && difficulty_changed) (void)session_->set_ai_difficulty(menu_.options.gameplay.difficulty);
                else if (live_input() && difficulty_changed)  // #2045: dedicated play (submit_control refuses with no session)
                    (void)submit_control({game::ControlOpKind::SetAiDifficulty, false, game::SimHold::None, menu_.options.gameplay.difficulty});
                apply_gameplay_page();
                save_game_options();
                break;
            }
            case K::SaveGame: save_game_as(a.save); break;          // N1 / t09
            case K::LoadGame:
                if (menu_.defer(a)) {
                    // #318 t03 (0x1400bc270 [H]): IDD_DIALOG_BOX_SMALL with TEXT_SAVELOAD_LOADING_MSG and no buttons, then
                    // the load on the next update; a galactic save shows nothing else, a battle save its load screen.
                    ui::MessageBoxSpec m;
                    m.tag = "loading";
                    m.small = true;
                    m.caption = txt("TEXT_SAVELOAD_LOADING_MSG", U"Loading...");
                    info_ui_.screens.show_message(m);
                    break;
                }
                load_saved_game(a.save);
                break;
            case K::DeleteSave: delete_saved_game(a.save); break;
            case K::ResumeGame: menu_.paused = false; break;
            case K::QuitToMainMenu:
                menu_.paused = false;
                if (screen() == Screen::Battle && active_spec() && active_spec()->kind == SessionKind::Skirmish) {
                    // #2187 (0x5f6b0 -> 0x87770 [H]): the results first; their Continue goes back to the setup.
                    if (session_) {
                        end_battle();
                        break;
                    }
                    if (auto* live = game::live_session_host_ptr(session_ui_.live_sim); live && live->quit_skirmish()) break;
                }
                end_session();
                flow_.on(ScreenEvent::MainMenu);
                open_main_menu();
                break;
            case K::ExitGame: flow_.on(ScreenEvent::Quit); break;
            case K::CheckMod: mods_.check(a.mod); break;    // modc t08
            case K::LaunchMod: {
                std::string error;
                if (launch_mod(mods_, a.mod, opt_.argv, error)) {
                    flow_.on(ScreenEvent::Quit);
                } else if (!error.empty()) {
                    control().notes.push_back("mod launch failed: " + error);
                    ui_.front.set_mod_report(a.mod, {ui::utf8_to_utf32("Launch failed: " + error)});
                }
                break;
            }
            case K::RunBenchmark: run_bench_menu(a.bench); break;  // #160
            case K::PreviewAudio: audio_.set_volumes(a.audio.master, a.audio.sfx, a.audio.speech, a.audio.music); break;
            case K::TestAudioSfx: audio_.options_sfx_test(); break;  // #62 t01: a released SFX volume slider
            case K::TestAudioSpeech: audio_.options_speech_test(); break;  // #62 t01: a released dialog volume slider
            case K::StopAudioTest: audio_.options_test_stop(); break;      // #62 t01: the audio dialog closed
            case K::TutorialSuggested:  // #452 (0xe9920 [H]): the profile's TutorialsPlayed becomes "-1", saved now
                menu_.options.tutorials_played = "-1";
                save_game_options();
                break;
            case K::ApplyAudio:  // the dialog opens with these and they are kept between runs
                menu_.options.audio = a.audio;
                apply_audio_page();
                save_game_options();
                break;
            case K::ApplyVideo: {  // the chosen resolution resizes the window (the resize path recreates swapchain + targets)
                const bool window_changed = a.video.window_mode != display_.window_mode;  // UI5 t01
                display_.window_mode = a.video.window_mode;
                display_.vsync_mode = a.video.vsync_mode;
                set_present_mode(!a.video.vsync ? rhi::PresentMode::Immediate
                                 : display_.vsync_mode == ui::VsyncMode::Mailbox ? rhi::PresentMode::Mailbox : rhi::PresentMode::Fifo);
                opt_.frame_cap = a.video.frame_cap;
                if (a.video.resolution >= 0 && static_cast<size_t>(a.video.resolution) < display_.modes.size()) {
                    // The list item is a full mode: the window size and the monitor's refresh rate (game_display.hpp).
                    const DisplayMode m = display_.modes[static_cast<size_t>(a.video.resolution)];
                    if (window_changed || m.width != win_.width() || m.height != win_.height() || (m.hz && m.hz != display_.refresh_hz))
                        apply_display(m);
                } else if (window_changed) {
                    apply_display(DisplayMode{win_.width(), win_.height(), display_.refresh_hz});
                }
                if (window_changed) apply_camera_tuning();
                if (const int32_t s = std::clamp(a.video.ui_scale, ui::kUiScaleMin, ui::kUiScaleMax); live_input() && s != display_.ui_scale) {
                    display_.ui_scale = s;  // [port: Gabriel] UI Scale: the canvas is rebuilt now (the window size may not change)
                    resize_ui();
                    std::printf("video: UI scale %d %%\n", display_.ui_scale);
                }
                if (live_input() && a.video.widescreen != display_.widescreen) {  // [port: Gabriel 2026-12-08] stretched 4:3 frame or the window's shape
                    display_.widescreen = a.video.widescreen;
                    rebuild_targets();
                    std::printf("video: %s\n", display_.widescreen ? "widescreen (the window's shape)" : "4:3 frame stretched to the window");
                }
                update_display_rate(true);
                // t12: tried now, stored on the Yes answer of "keep these settings?" (or as the old mode on No / timeout).
                if (update_video_profile(display_.profile, a.video, display_.modes)) {
                    // t11 [M]: a quality level picked in the Detail Level list is a preset for the seven advanced detail options.
                    if (a.video.detail_picked) {
                        display_.profile.advanced = detail_preset(display_.profile.advanced, display_.profile.detail);
                    }
                    std::printf("video: anti-aliasing %s, upscaler %s (%s), detail level %d\n", aa_mode_name(display_.profile.anti_alias),
                                upscaler_name(display_.profile.upscaler), upscale_quality_name(display_.profile.upscale_quality),
                                display_.profile.detail);
                    print_upscaler_line();
                    save_video_options();
                }
                break;
            }
            case K::ApplyAdvancedVideo: {  // AO and render scale go into the next frame's RecordOptions; anisotropy latches next frame
                display_.profile.advanced = a.advanced;
                gpu_.renderer.set_anisotropy(static_cast<uint32_t>(display_.profile.advanced.anisotropy));
                const VkExtent2D scene = render::render_scale_extent({targets_.width, targets_.height}, render_scale_value(display_.profile.advanced.render_scale));
                std::printf("video: ambient occlusion %s, anisotropy %dx requested, render scale %d%% (%ux%u of %ux%u)\n",
                            display_.profile.advanced.ambient_occlusion ? "on" : "off", display_.profile.advanced.anisotropy, display_.profile.advanced.render_scale, scene.width,
                            scene.height, targets_.width, targets_.height);
                sync_detail(display_.profile);  // t43: the Detail value follows
                save_video_options();
                break;
            }
            default: break;
        }
    }
}

// the intro line ended -> its command bar movie stops (the slot goes back to the advisor loop rules).
void App::intro_movie_speech_done(const std::string& event) {
    if (ascii_iequals(event, session_ui_.battle.intro_movie_line)) stop_intro_movie();
}

// #295 (docs/re/GALACTIC_HOME_KEY.md, HUD home action 0x3d2330 [H]): the galactic Home key centres the camera on the planet
// of the local faction's leader and selects it. The planet is found on the first press that finds one and cached until
// the next new game or load (HUD +0xf80), even when the leader moves. No planet: nothing happens, no sound, and the next
// press searches again.
void App::galactic_home() {
    const auto panels = galactic_panels();
    if (!panels || screen() != Screen::Galactic) return;
    if (session_ui_.home_planet == 0 && panels->heroes.home_planet_id != 0)
        session_ui_.home_planet = panels->heroes.home_planet_id;
    const auto* pe = session_ui_.home_planet != 0 ? panels->planets.find_planet(session_ui_.home_planet) : nullptr;
    if (!pe) return;
    gview_.camera().set_look_at({pe->position.x, pe->position.y, 0.0f});
    session_ui_.selected_planet = session_ui_.home_planet;  // 0x3de570(hud, planet, 0)
}

// [port] which upscaler runs for the picked Upscaler / Upscaler Quality, or why TAA is drawn instead (#107 / #108: also
// printed at the end of a --smoke run, so a scripted run records it). Nothing when no upscaler is picked.
void App::print_upscaler_line() {
    if (fsr_quality(display_.profile.upscaler, display_.profile.upscale_quality)) {
        const bool fsr_ok = gpu_.renderer.fsr_supported();
        std::printf("video: FSR %s%s\n", fsr_ok ? "" : "unavailable, TAA instead: ", gpu_.renderer.upscaler_status().c_str());
    } else if (xess_quality(display_.profile.upscaler, display_.profile.upscale_quality)) {
        const bool xess_ok = gpu_.renderer.xess_supported();
        std::printf("video: XeSS %s%s\n", xess_ok ? "" : "unavailable, TAA instead: ",
                    gpu_.renderer.upscaler_status(render::Upscaler::Xess).c_str());
    }
}

}  // namespace alamo_game_app
