// The host's dedicated-play paths (--sim-thread dedicated: session_ null, session_ui_.live_sim set): the inline
// session's state read through the live session host or the owner's published snapshots instead (#2032).
#include "game_app.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstdio>

#include "alamo/core/bytes.hpp"
#include "alamo/game/save_checkpoint.hpp"
#include "alamo/game/save_games.hpp"
#include "bench_threaded.hpp"
#include "present_latency.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/sim/sim_anim.hpp"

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
    const game::AdmissionAck ack = submit_control({op, want, game::SimHold::None});
    if (!admitted(ack)) return;
    controls_.hotkeys.set_paused(want);
    if (session_) {
        std::printf("pause: %s at tick %" PRIu64 "\n", want ? "requested" : "resumed", session_->host().frame());
        return;
    }
    // #2034 / #2061: shown until the owner reports it (or refuses), so a second press toggles from the request just sent
    session_ui_.live_story.pending.submitted(op, ack.id, want);
    session_ui_.live_story.state.pause_requested = want;
    std::printf("pause: %s (dedicated, published tick %" PRIu64 ")\n", want ? "requested" : "resumed",
                session_ui_.live_story.state.host_frame);
}

// #2041: the owner captures the checkpoint (check_save included); this thread adds the presentation sections inline
// play's writers give GameSession (presenter, fleet order, build tab, story overlay) and writes the file.
std::optional<bool> App::save_game_dedicated(const std::string& typed) {
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if (session_ || !live) return std::nullopt;
    if (menu_.saves.directory.empty()) {
        save_message(txt("TEXT_SAVE_FAILED", kSaveFailed), "no saved games folder");
        return true;
    }
    game::SaveCheckpointRequest req;
    req.name = typed;
    req.title = session_title();
    req.saved_at = unix_now();
    req.dir = menu_.saves.directory;
    if (!menu_.saves.dedicated_pending.empty() || !live->request_save(std::move(req))) {
        save_message(port_text(kCannotSave), "a save is already in progress");
        return true;
    }
    menu_.saves.dedicated_pending = typed;
    return true;
}

GamePresentationSaveData App::presentation_save_data() {
    GamePresentationSaveData pres;
    ByteWriter w;
    session_ui_.presenter.write(w, now_s_);
    ui_.galactic_hud.write_fleet_order(w);
    pres.presentation = w.bytes();
    pres.has_presentation = true;
    pres.build_tab_space = ui_.galactic_hud.build_space_tab();
    ByteWriter o;
    story_.write(o, now_s_);
    pres.overlay = o.bytes();
    pres.has_overlay = true;
    return pres;
}

void App::write_dedicated_save() {
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    std::optional<game::SaveCheckpointResult> cp = std::exchange(menu_.saves.dedicated_checkpoint, std::nullopt);
    if (!live || !cp) return;
    const std::string name = std::exchange(menu_.saves.dedicated_pending, std::string());
    if (cp->cancelled) return;
    std::string path, err = cp->err;
    bool written = false;
    if (cp->ok) {
        written = game::write_checkpoint_file(*cp, presentation_save_data(), menu_.saves.directory, name, &path, &err);
    }
    if (!written) {
        save_message(cp->refused ? port_text(kCannotSave) : txt("TEXT_SAVE_FAILED", kSaveFailed), err);
    } else {
        if (cp->has_pending_crc) (void)live->commit_saved_crc(cp->pending_crc, cp->session_generation);
        ++menu_.saves.written;
        std::printf("saves: saved %s at tick %" PRIu64 " (dedicated)\n", path.c_str(), cp->save_tick);
        screen_line(txt("TEXT_SAVED_OK", U"Game Saved"), ui::Rgba8{255, 255, 255, 255});
    }
    ui_.front.refresh_saves();
}

// #2041 / #2070: in dedicated play a campaign save loads on a dedicated host of its own, from the main menu or over any
// running game (which goes on when the load fails). Skirmish saves and replays load inline.
std::optional<bool> App::load_save_dedicated(const std::string& path, bool allow_different_data) {
    if (path.empty() || !dedicated_play()) return std::nullopt;
    const auto inline_load = [](const char* reason) {
        std::printf("sim_thread: session=inline fallback_reason=%s\n", reason);
        return std::nullopt;
    };
    if (gpu_.render_pool == nullptr) return inline_load("load_without_render_pool");
    uint64_t tick = 0;
    std::string description;
    SaveMeta meta;
    if (!read_save_header(path, tick, description) || !decode_description(description, meta) || meta.kind != "campaign")
        return inline_load("load_not_a_campaign_save");
    DedicatedCampaignStart start;
    start.spec.kind = SessionKind::Campaign;
    start.spec.campaign = meta.campaign;
    start.save_path = path;
    start.allow_different_data = allow_different_data;
    std::string err;
    bool different_data = false;
    if (start_dedicated_campaign(start, &err, &different_data)) return true;
    if (different_data && !allow_different_data) show_different_data_load(path, err);
    else save_message(port_text(U"The saved game could not be loaded"), err);
    return false;
}

// A new campaign, or a campaign save (save_path set), on a dedicated host of its own. The host starts beside whatever runs
// now (a running dedicated owner is parked meanwhile) and replaces it only once it is up, so a save that does not load
// leaves the running game as it was.
bool App::start_dedicated_campaign(const DedicatedCampaignStart& start, std::string* err, bool* different_data) {
    AdmissionHost admission;
    admission.begin_session();
    auto media_gate = std::make_unique<MediaGateFence>();
    auto audio_stream = std::make_unique<OrderedBattleAudioStream>(512);
    auto notice_stream = std::make_unique<OrderedBattleNoticeStream>(512);
    const int64_t now = unix_now();
    DedicatedCampaignConfig dcfg;
    dcfg.data = &data_;
    dcfg.sim_js = js_.get();
    dcfg.spec = start.spec;
    dcfg.save_path = start.save_path;
    dcfg.allow_different_data = start.allow_different_data;
    dcfg.saves_dir = menu_.saves.directory;
    dcfg.session_title = start.spec.campaign;
    dcfg.playthrough = new_playthrough_id(now);
    dcfg.playthrough_started = now;
    dcfg.autosave_time = now;
    dcfg.fleet_cohesion = menu_.options.camera.fleet_cohesion;
    dcfg.session_generation = admission.session_generation;
    dcfg.show_path_lines = menu_.options.camera.show_path_lines;
    dcfg.story_text = ui_.story_text_lookup();
    dcfg.admission_queue = &admission.queue();
    dcfg.media_gate = media_gate.get();
#ifdef ALAMO_GAME_HAVE_CONTROLS
    dcfg.hud_types = ui_.hud_types;
#endif
    dcfg.galactic_types = &gview_.types();
    dcfg.faction_colors = gview_.faction_colors();
    dcfg.simplified_colors = simplified_colors();
    dcfg.corruption_path = gview_.corruption_path();
    const auto& sp = gview_.camera().constants().start_position;
    dcfg.default_galactic_start = {sp.x, sp.y, 0.0f};
    dcfg.shot_z_adjust = [this](objects::TypeIndex type) { return shot_z_adjust(type); };
    dcfg.audio_rules = audio_.battle_rules();
    dcfg.audio_stream = audio_stream.get();
    dcfg.notice_stream = notice_stream.get();

    auto* outgoing = game::live_session_host_ptr(session_ui_.live_sim);
    SimOwnerPark park(outgoing ? outgoing->owner() : nullptr);
    if (!park.ok()) {
        if (err) *err = "timed out waiting to park the running simulation";
        return false;
    }
    DedicatedCampaignRuntime rt;
    const bool started = start_dedicated_live_campaign(dcfg, rt, err);
    if (different_data) *different_data = rt.different_data;
    if (!started) return false;
    park.release();
    driver_.stop();
    end_session();
    session_ui_.admission = std::move(admission);
    session_ui_.media_gate_ptr = std::move(media_gate);
    session_ui_.battle.audio_stream = std::move(audio_stream);
    session_ui_.battle.audio_cursor.reset();
    session_ui_.battle.notice_stream = std::move(notice_stream);
    session_ui_.battle.notice_cursor.reset();
    battle_overlays_.reset(data_);
    session_ui_.live_sim = rt.host;

    gview_.attach_from_info(rt.galactic_start);
    if (rt.battle_galaxy) gview_.accept_published(rt.battle_galaxy);
    bool disc = false;
    (void)drain_live_campaign_into(*rt.host, gview_, bview_, disc);
    init_session_panels();
    dedicated_game_entered(*rt.host, rt.galactic_start.local_faction);
    flow_.on(ScreenEvent::CampaignStarted);
    if (!start.save_path.empty()) {
        dedicated_save_loaded(*rt.host, start.save_path, rt.host->snapshot());
        return true;
    }
    rt.host->begin_run(clock_ns(t0_));  // #2064 the poll times' origin
    audio_.music(MusicScene::Galactic, rt.galactic_start.local_faction);
    // #2036: what inline enter_session does for a new campaign (ui4 t08, the holocron's first chapter, the game speeds and
    // IDC_AUTORESOLVE the start reset).
    audio_.faction_sfx("SFXEvent_GUI_Start_Campaign");
    ++totals_.galactic.announcements;
    session_ui_.summary_auto_open.arm();
    dedicated_session_started(nullptr);  // #2070 the options and resets of inline session_started
    std::printf("sim_thread: session=dedicated mode=campaign campaign=%s seed=%u\n", start.spec.campaign.c_str(),
                start.spec.seed);
    return true;
}

// What inline session_started sets for the local faction and the screen, and the owner's first story state.
void App::dedicated_game_entered(game::LiveSessionHost& live, const std::string& local_faction) {
    enter_game_ui(local_faction);
    session_ui_.story_feedback().set_active_context(session_ui_.admission.session_generation, live.mode_instance(), false);
    drain_live_story(live);
}

void App::dedicated_save_loaded(game::LiveSessionHost& live, const std::string& path,
                                const game::LoadedSessionSnapshot& snap) {
    dedicated_session_started(&snap);
    controls_.hotkeys.set_paused(pause_requested_now());  // a save taken while paused loads paused, as inline enter_session
    menu_.paused = false;
    menu_.saves.entered(path, true);
    if (snap.loaded_with_different_data)
        control().notes.push_back("loaded with different data: " + path + " (continuing an outdated save on a newer mod version is not supported)");
    live.begin_run(clock_ns(t0_));  // #2064
    if (snap.in_battle) step_dedicated_live_session();  // enters the battle now: a galaxy frame first would clear the story text
    else audio_.music(MusicScene::Galactic, local_faction());
    std::printf("saves: loaded %s on the dedicated sim thread (generation %" PRIu64 ", %s)\n", path.c_str(),
                session_ui_.admission.session_generation, snap.in_battle ? "battle" : "galaxy");
}

void App::dedicated_session_started(const game::LoadedSessionSnapshot* loaded) {
    apply_gameplay_options();  // the start reset the game speed indices and IDC_AUTORESOLVE (legacy docs/re/MAIN_LOOP.md §1.5)
    hologram_reset();          // #331
    ui_.galactic_hud.clear_fleet_order();
    if (loaded) ui_.galactic_hud.restore_build_tab(loaded->loaded_build_tab_space);  // #1003
    // #1014: a loaded game's story fade and bars (the owner took them from the save)
    story_.load(loaded ? loaded->loaded_overlay : std::nullopt,
                (loaded ? loaded->in_battle : bview_.active()) ? StoryPlayback::Screen::Battle : StoryPlayback::Screen::Galactic);
    if (loaded && !loaded->story_running) {
        session_ui_.presenter.reset();
        story_present_restore();
    }
    session_ui_.transition.cancel(*this);
    controls_.hotkeys.set_paused(false);  // OI host: a new session starts unpaused
}

void App::toggle_fleet_cohesion() {
    if (!bview_.space()) return;
    if (!session_) {
        // #2043: the dedicated owner started from the option (DedicatedSessionConfig / DedicatedCampaignConfig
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

void App::dedicated_battle_entered(const game::LiveBattleEnterSnapshot& enter) {
    session_ui_.end_battle();  // the last battle's per-battle state (the owner's streams stay)
    session_ui_.battle.encyclopedia.panel.init(ui_.components, ui_.atlas, *ui_.fonts, &ui_.text);
    session_ui_.battle.encyclopedia.panel.set_config(info_ui_.config);
    session_ui_.transition.place = battle_place(enter.planet).name;
    BattleTransition::Start entry;
    entry.story_map = enter.story_map;
    entry.map = enter.map;
    entry.from_save = enter.from_save;
    entry.autosave = enter.from_save && enter.battle_frame == 0;
    entry.linked = enter.linked;
    entry.presentation_a = enter.presentation_a;
    entry.presentation_b = enter.presentation_b;
    // #998: the linked overlay applies once this battle is visible
    const auto start = session_ui_.transition.story_start(entry, ++totals_.battles);
    story_.linked().begin(start.input_block, enter.battle_frame);
    if (auto* live = game::live_session_host_ptr(session_ui_.live_sim); live && enter.autosave) {
        if (live->write_battle_autosave(*enter.autosave, presentation_save_data())) ui_.front.refresh_saves();
        else log::errorf("autosave", "%s", live->autosave_error().c_str());
    }
    session_ui_.battle_plots = enter.battle_plots;
    const auto info = std::static_pointer_cast<const BattleView::StartInfo>(enter.start_info);
    begin_dedicated_battle({info, [this, info](game::LiveSessionHost& live, std::string* err) {
                                return game::attach_dedicated_campaign_battle(live, bview_.capture_resources(), *info, err);
                            }},
                           enter.planet, entry);
}

void App::begin_dedicated_battle(game::BattlePresentation::DedicatedStart start, PlanetIndex planet, const BattleTransition::Start& entry) {
    const bool space = std::static_pointer_cast<const BattleView::StartInfo>(start.info)->space;
    session_ui_.battle.dedicated_start = std::move(start);
    if (session_ui_.transition.begin(*this, planet, space, entry, ui_.load.is_open())) {
        flow_.on(ScreenEvent::BattleLoading);
    } else if (entry.running() && bview_.active()) {
        flow_.on(ScreenEvent::BattleLoading);  // as inline begin_battle
        bview_.block_first_frame();
    } else if (!session_ && bview_.active()) {  // no load dialog: the view has started, and the battle shows at once
        flow_.on(ScreenEvent::BattleShown);
        audio_.music(MusicScene::Battle, local_faction(), bview_.space(), battle_terrain());
        reveal_dedicated_battle();
    }
}

void App::start_dedicated_battle_view() {
    const auto start = *std::exchange(session_ui_.battle.dedicated_start, std::nullopt);
    auto& live = *game::live_session_host_ptr(session_ui_.live_sim);
    const auto& info = *std::static_pointer_cast<const BattleView::StartInfo>(start.info);
    std::string err;
    if (enter_battle_view(game::BattlePresentation::Start::Dedicated, info, [&] { return start.attach(live, &err); }, err)) return;
    if (live.campaign_poll()) {
        log::errorf("sim_thread", "campaign battle view start failed: %s", err.c_str());
        if (ui_.load.is_open()) ui_.load.close();  // its progress would never fill
        if (screen() == Screen::BattleLoad) flow_.on(ScreenEvent::BattleOver);
        reveal_dedicated_battle();
        return;
    }
    log::warnf("sim_thread", "dedicated skirmish start failed (%s), falling back to inline", err.c_str());
    const SessionSpec spec = live.spec();
    if (!enter_session(std::make_unique<GameSession>(data_, *js_, spec, ui_.story_text_lookup()), {}, nullptr)) open_main_menu();
}

// The battle is on screen, or never will be: its owner ticks from here.
void App::reveal_dedicated_battle() {
    if (auto* live = game::live_session_host_ptr(session_ui_.live_sim)) (void)live->resume_after_battle_enter();
}

void App::dedicated_battle_left(bool skipped_dialog) {
    cinematic_reset();        // a shot still running when the battle ends
    story_.linked().reset();  // story t13
    (void)session_ui_.transition.finish(*this, BattleTransition::Mode::Campaign, skipped_dialog);  // stops the view
    session_ui_.orders.set_selection({});
    stop_intro_movie();
    session_ui_.end_battle();
}

void App::reconcile_published_battle_selection() {
#ifdef ALAMO_GAME_HAVE_CONTROLS
    const auto pub = bview_.latest_publication();
    const auto facts = pub ? published_order_facts(*pub) : nullptr;
    if (facts && session_ui_.admission.selection.on_published_tick(pub->timing.tick, facts->synced_selection))
        session_ui_.orders.set_selection(session_ui_.admission.selection.selection());
#endif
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
            const TacticalHudView hv = build_reduced_tactical_hud_view(*session_, sel);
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
            bview_.capture_tick(*session_, menu_.options.camera.show_path_lines, true);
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
                if (const sim::StorySession* sst = session_->host().story()) tac_story = sst->tactical_model();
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

void App::capture_galactic_view() {
    if (auto* live = session_ ? nullptr : game::live_session_host_ptr(session_ui_.live_sim)) {  // #2068 the owner captures
        (void)game::set_dedicated_campaign_preview(*live, session_ui_.panels.preview, session_ui_.panels.preview_planet);
        return;
    }
    if (!session_ || !gview_.attached()) return;
    game::GalacticSessionCaptureInputs in;
    in.data = &data_;
    in.hud_types = ui_.hud_types;
    in.preview_kind = session_ui_.panels.preview;
    in.preview_planet_id = session_ui_.panels.preview_planet;
    gview_.capture_session(*session_, in);
}

bool App::simplified_colors_now() const {
    if (!session_)  // #2045: dedicated play has the option only (the tutorial's marked player is the owner's story state)
        return game::live_session_host_ptr(session_ui_.live_sim) && local_player() >= 0 && menu_.options.gameplay.simplified_colors;
    if (local_player() < 0) return false;  // 0x33e340 [H]: only with a local player
    if (menu_.options.gameplay.simplified_colors) return true;
    if (const sim::StorySession* story = session_->host().story()) {  // local_player+0x3c0 (SET_TUTORIAL_PLAYER 0x456970) [H]
        const std::vector<int32_t>& marked = story->tutorial().marked_players;
        return std::find(marked.begin(), marked.end(), local_player()) != marked.end();
    }
    return false;
}

// #2068: the victory outcome reaches the panels on the tick it happens; the owner's GameScoring stats for the end
// screen (LiveSessionHost::campaign_end) are recorded after it, so a dedicated end screen waits for them.
bool App::end_stats_ready() const {
    const auto* live = session_ ? nullptr : game::live_session_host_ptr(session_ui_.live_sim);
    return !live || live->campaign_end().has_value();
}

// HUD_GAPS §1.4: OR of CombatSystem::can_repair_hardpoints over the local player's selected units.
bool App::selection_can_repair() const {
    const sim::TacticalBattle* b = bench_live_battle() ? nullptr : battle();
    if (!b) {
        const auto pub = bview_.latest_publication();
        const auto pv = pub ? published_pick_view(*pub) : nullptr;
        if (!pv) return false;
        for (const uint32_t u : session_ui_.orders.selection()) {
            const game::PublishedPickObject* po = pv->find(u);
            if (po && po->owner == local_player() && po->can_repair_hardpoints) return true;
        }
        return false;
    }
    const sim::LiveBattleReadView rv(*b);  // #811
    for (const uint32_t u : session_ui_.orders.selection()) {
        const auto uid = static_cast<tactical::combat::ObjectId>(u);
        if (rv.combat_owner(uid) == local_player() && rv.can_repair_hardpoints(uid)) return true;
    }
    return false;
}

// [port: Gabriel] render interpolation between the last two sim snapshots (InterpMode::Smooth), so motion stays smooth
// at any refresh rate / frame rate above the tick rate: alpha = time since the last tick over the last tick interval
// (clamped to 1..2 pacing periods). Smoke and hidden runs draw the current snapshot (alpha 1, the original behaviour).
float App::render_alpha() {
    if (bench_fixed()) return bench_alpha();  // BM2a: (counted frame within the tick + 1) / frames per tick
    // #1910 (11a): dedicated replay interpolates strictly from PublishedSnapshot::timing on the monotonic clock,
    // clamping late ticks to 1.0 and resetting on discontinuities (Rule 4).
    if (bench_dedicated()) {
        const auto pub = bview_.latest_publication();
        return pub ? render::snapshot_alpha(pub->timing, motion_.now_ns()) : 1.0f;
    }
    // BM2a: a real-time benchmark interpolates like live play.
    const bool dedicated = !session_ && game::live_session_host_ptr(session_ui_.live_sim) != nullptr;
    if ((!live_input() && !bench_active()) || (!session_ && !bview_.active() && !dedicated)) return 1.0f;
    const auto interpolate = [this](uint32_t p) {
        return demo_session() && !bench_active() ? driver_.demo.interpolation(now_s_, p) : motion_.alpha(p);
    };
    if (bview_.active()) {
        const auto pub = bview_.latest_publication();  // #2065: dedicated: the owner's tick times, as the threaded bench
        if (dedicated) return pub ? render::snapshot_alpha(pub->timing, motion_.now_ns()) : 1.0f;
        if (pub && pub->timing.period_ms > 0) return interpolate(pub->timing.period_ms);
    }
    // #2065: the dedicated galaxy's drain stamps (one owner tick per Begin: the gap is the effective period)
    if (dedicated) return motion_.alpha(std::clamp(motion_.tick_interval_ms(), 8.0, 200.0));
    if (!session_) return 1.0f;
    const uint32_t pace = session_->host().pacing().period_ms();
    return interpolate(pace);
}

bool App::load_save_file(const std::string& path, const commands::CommandRecording* replay, bool allow_different_data) {
    if (!replay)
        if (const auto dedicated = load_save_dedicated(path, allow_different_data)) return *dedicated;  // #2041
    std::string err;
    bool different_data = false;
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    SimOwnerPark park(live ? live->owner() : nullptr);  // a dedicated game shares js_ with the load
    if (!park.ok()) {
        // [port-text: the detail lines go through port_text inside save_message]
        save_message(port_text(U"The saved game could not be loaded"), "timed out waiting to park the running simulation");
        return false;
    }
    std::unique_ptr<GameSession> s =
        path.empty() ? nullptr
                     : load_game(data_, *js_, path, &err, replay, nullptr, nullptr, allow_different_data, &different_data,
                                 ui_.story_text_lookup());
    if (!s && different_data && !replay) {
        show_different_data_load(path, err);
        return false;
    }
    if (!s) {
        // [port-text: the detail lines go through port_text inside save_message]
        save_message(port_text(U"The saved game could not be loaded"), path.empty() ? std::string("no save name") : err);
        return false;
    }
    if (s->loaded_with_different_data()) {  // D3: the session is marked; bugs in it are not port bugs
        std::printf("saves: %s loaded with different data (not supported)\n", path.c_str());
        control().notes.push_back("loaded with different data: " + path + " (continuing an outdated save on a newer mod version is not supported)");
    }
    park.release();
    return enter_session(std::move(s), path, replay);
}

void App::show_battle_end(bool dialog) {
    show_battle_end(session_ ? game::capture_battle_end_facts(*session_, local_player()) : game::BattleEndFacts{}, dialog);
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

// ui1 t01 (legacy docs/re/UI.md §3.1 gives the pointer set, not the rules; [port] legacy docs/PHASE4.md "UI1 cursor"): the object under the
// cursor (the order translator's world pick) sets the hover kind - own (SELECT), enemy of the local player (ATTACK),
// other owned objects friendly, unowned neutral - and, with a selection: can_attack = a selected unit can hit the
// target at all (combat can_hit is not NoTarget), in_range = one of those can hit it from where it stands or can move
// (a mobile unit walks into range), garrisonable = a selected unit may enter it (Can_Garrison), passable = the ground
// point under the cursor is passable for a selected land unit (any; space: always).
void App::fill_cursor_hover(ui::CursorContext& c) {
    using H = ui::CursorContext::Hover;
    const uint32_t w = targets_.width, h = targets_.height;
    const ui::View v = ui::make_view(bview_.camera_params(w, h), w, h);
    const tactical::Ray ray = ui::pixel_ray(v, controls_.world.mouse_x(), controls_.world.mouse_y());
    const std::vector<uint32_t>& sel = session_ui_.orders.selection();
    auto fill_published = [&]() {
        // #1934: dedicated/published cursor hover using immutable PublishedPickView + StartInfo passability.
        const auto pub = bview_.latest_publication();
        const auto pv = pub ? published_pick_view(*pub) : nullptr;
        if (!pv) return;
        const auto poses = displayed_poses_from_objects(bview_.frame().objects);
        const auto hit = game::pick_displayed_world(*pv, poses, v, ray);
        if (!hit) {
            c.hover = H::Ground;
            if (!c.selection || bview_.space()) return;
            const terrain::MapData* m = bview_.scene() ? &bview_.scene()->map() : nullptr;
            if (!m) return;
            tactical::Vec3 p{};
            if (!ui::ray_ground(ray, [m](float x, float y) { return m->terrain.sample_height(x, y); }, p)) return;
            const auto& lp = bview_.start_info().land_passability;
            bool any_land = false;
            for (const uint32_t u : sel) {
                const game::PublishedPickObject* po = pv->find(u);
                if (!po || !po->has_movement) continue;
                any_land = true;
                if (lp.passable_world(p.x, p.y, po->movement_mask)) return;
            }
            c.passable = !any_land;
            return;
        }
        bview_.set_hover(static_cast<uint32_t>(hit->id));
        const game::PublishedPickObject* target = pv->find(static_cast<uint32_t>(hit->id));
        if (!target) return;
        const int32_t me = local_player();
        if (target->owner == me) c.hover = H::Own;
        else if (target->owner >= 0 && pv->is_enemy(target->owner)) c.hover = H::Enemy;
        else if (target->owner >= 0) c.hover = H::Friendly;
        else c.hover = H::Neutral;
        if (c.hover == H::Own && me >= 0) c.sellable = target->sellable;
        if (!c.selection) return;
        if (c.hover == H::Enemy) {
            bool attack = false, range = false;
            for (const uint32_t u : sel) {
                const game::PublishedPickObject* po = pv->find(u);
                if (!po || po->owner != me || !po->can_attack) continue;
                attack = true;
                if (po->has_movement) range = true;
            }
            c.can_attack = attack;
            c.in_range = range || attack;
        } else {
            for (const uint32_t u : sel) {
                if (u != hit->id && pv->can_garrison(u, static_cast<uint32_t>(hit->id))) {
                    c.garrisonable = true;
                    break;
                }
            }
        }
    };
    if (bench_live_battle() || !session_) { fill_published(); return; }
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    const sim::TacticalBattle* tb = battle();
    if (!tm || !tb) { fill_published(); return; }
    tactical::QueryContext qc;
    const auto hit = ui::pick_world(tm->trees().all(), v, ray, tactical::kSkipDead, qc, world_pick_tests());
    const sim::LiveBattleReadView rv(*tb);  // #811
    if (!hit) {
        c.hover = H::Ground;
        if (!c.selection || bview_.space()) return;
        const terrain::MapData* m = bview_.scene() ? &bview_.scene()->map() : nullptr;
        if (!m) return;
        tactical::Vec3 p{};
        if (!ui::ray_ground(ray, [m](float x, float y) { return m->terrain.sample_height(x, y); }, p)) return;
        bool any_land = false;
        for (const uint32_t u : sel) {
            const auto id = static_cast<objects::ObjectId>(u);
            if (!rv.has_movement(id)) continue;
            any_land = true;
            if (rv.passability().passable_world({p.x, p.y}, rv.movement_mask(id))) return;  // passable stays true
        }
        c.passable = !any_land;
        return;
    }
    const auto target = static_cast<tactical::combat::ObjectId>(hit->id);
    bview_.set_hover(static_cast<uint32_t>(hit->id));  // Mouse_Over_Highlight_Scale
    const int32_t owner = rv.combat_owner(target);
    const int32_t me = local_player();
    if (owner == me) c.hover = H::Own;
    else if (owner >= 0 && rv.is_enemy(me, owner)) c.hover = H::Enemy;
    else if (owner >= 0) c.hover = H::Friendly;
    else c.hover = H::Neutral;
    // #477 (0x2ad280 hover action 10): an own object with a sell offer gives POINTER_TACTICAL_SELL, selection or not.
    if (c.hover == H::Own && me >= 0)
        c.sellable = rv.sell_refund(tm->primary(), static_cast<uint8_t>(me), static_cast<objects::ObjectId>(hit->id)).has_value();
    if (!c.selection) return;
    if (c.hover == H::Enemy) {
        bool attack = false, range = false;
        for (const uint32_t u : sel) {
            const auto uid = static_cast<tactical::combat::ObjectId>(u);
            if (rv.combat_owner(uid) != me) continue;
            const tactical::combat::CanHit r = rv.can_hit(uid, target);
            if (r == tactical::combat::CanHit::NoTarget) continue;
            attack = true;
            if (r == tactical::combat::CanHit::Yes || r == tactical::combat::CanHit::LineBlocked ||
                rv.has_movement(static_cast<objects::ObjectId>(u)))
                range = true;
        }
        c.can_attack = attack;
        c.in_range = range;
    } else {
        for (const uint32_t u : sel)
            if (u != hit->id && rv.can_garrison(static_cast<objects::ObjectId>(u), static_cast<objects::ObjectId>(hit->id))) {
                c.garrisonable = true;
                break;
            }
    }
}

// ------------------------------------------------------------------------------------------------ presentation on/off check
bool App::crc_check() {
    auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay);
    if (!session_ && !tb) {
        // #2045: --sim-thread dedicated records no command stream to replay (start_session keeps smoke and bench runs,
        // the only callers, on the inline session or the threaded bench), so it has no presentation-off log to compare.
        const bool dedicated = game::live_session_host_ptr(session_ui_.live_sim) != nullptr;
        log::errorf("replay", "crc check: %s", dedicated ? "the dedicated sim thread records no command stream" : "no session");
        return false;
    }
    if (session_) session_->host().capture_crc_now();  // both logs end with the current tick (checkpoint cadence)
    const CrcLog& on = tb ? tb->owner().crc_log() : session_->host().crc_log();
    const uint64_t ticks = tb ? tb->owner().ticks_completed() : session_->ticks();
    CrcLog off;
    if (tb || session_->loaded()) {  // N1 / t09: the same save loaded again, then the stream recorded after the load
        jobs::JobSystem js(jobs::JobSystemConfig{opt_.workers});
        std::string err;
        const std::string& save_path = tb ? opt_.bench.save : menu_.saves.loaded_path;
        std::unique_ptr<GameSession> replay =
            load_game(data_, js, save_path, &err, &recording_, nullptr, nullptr, false, nullptr, ui_.story_text_lookup());
        if (!replay) {
            log::errorf("replay", "%s", err.c_str());
            return false;
        }
        if (opt_.crc_every > 0) replay->host().set_crc_cadence(opt_.crc_every);
        if (replay->pause_requested()) replay->set_paused(false);
        for (uint64_t i = 0; i < ticks; ++i) replay->tick();
        replay->host().capture_crc_now();
        off = replay->host().crc_log();
    } else {
        jobs::JobSystem js(jobs::JobSystemConfig{opt_.workers});
        GameSession replay(data_, js, session_->spec(), ui_.story_text_lookup());
        std::vector<std::string> diag;
        if (!replay.start(&diag, &recording_, nullptr)) {
            for (const std::string& d : diag) log::errorf("replay", "%s", d.c_str());
            return false;
        }
        for (uint64_t i = 0; i < ticks; ++i) replay.tick();
        replay.host().capture_crc_now();
        off = replay.host().crc_log();
    }
    if (!opt_.png_dir.empty() && !opt_.smoke.empty()) {  // the run's CRC log and command stream, for cross-build comparisons
        std::string e;
        const std::string base = opt_.png_dir + "/game_smoke_" + opt_.smoke;
        if (!on.save(base + ".crc", &e) || !recording_.save(base + ".rec", &e)) log::errorf("replay", "crc / recording save: %s", e.c_str());
    }
    const CrcDivergence d = first_divergence(on, off);
    std::printf("presentation on vs off (replay of %zu recorded batches): %zu vs %zu records, final %016" PRIx64 " vs %016" PRIx64 ": %s\n",
                recording_.batches.size(), on.records.size(), off.records.size(), final_crc(on), final_crc(off), d.message.c_str());
    return !d.diverged && on.records.size() == off.records.size() && !on.records.empty();
}

}  // namespace alamo_game_app
