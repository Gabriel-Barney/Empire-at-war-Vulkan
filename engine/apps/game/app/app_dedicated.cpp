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
    dcfg.hud_consts = &hud_consts_;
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
    session_ui_.encyclopedia.panel.init(ui_.components, ui_.atlas, *ui_.fonts, &ui_.text);
    session_ui_.encyclopedia.panel.set_config(info_ui_.config);
    auto& panels = session_ui_.panels;
    panels.feed = std::make_unique<game::GalacticHudFeed>(data_, ui_.hud_types, ui_.text, hud_consts_);
    for (ui::HudPanel* p : panels.all()) {
        p->init(ui_.components, ui_.atlas, *ui_.fonts, &ui_.text);
        p->set_sfx_hook([this](std::string_view ev, int32_t) { audio_.ui(ev); });
        p->set_tooltip_config(info_ui_.config);
    }
    resize_panels();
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
    ui_.set_faction(local_faction, data_.rules.constants.good_side_name, data_.rules.constants.evil_side_name);
    std::string_view prefix;
    if (const uint32_t fi = data_.rules.find_faction(local_faction); fi < data_.rules.factions.size())
        prefix = data_.rules.factions[fi].xml_text("Alternate_Icon_Prefix");
    ui_.atlas.set_alternate_prefix(prefix);
    ui_.galactic_hud.buttons().reset_script_state();
    ui_.tactical_hud.buttons().reset_script_state();
    ui_.gui.close_all();
    ui_.gui.set_backdrop({});
    ui_.front.set_in_game(true);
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
        else std::fprintf(stderr, "autosave: %s\n", live->autosave_error().c_str());
    }
    session_ui_.battle_plots = enter.battle_plots;
    const auto info = std::static_pointer_cast<const BattleView::StartInfo>(enter.start_info);
    begin_dedicated_battle({info, [this, info](game::LiveSessionHost& live, std::string* err) {
                                return game::attach_dedicated_campaign_battle(live, bview_, *info, err);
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
    if (bview_.start_from_info(gpu_, data_, info, targets_.width, targets_.height, &err, {}, ui_.hud_types, &hud_consts_)) {
        sync_simplified_colors();  // before the owner's capture takes the view's type table
        preload_battle_assets();
        if (!bview_.space()) build_radar_terrain();
        audio_.begin_battle(info.player_factions);
        if (start.attach(live, &err)) return;
        bview_.stop(gpu_);
    }
    if (live.campaign_poll()) {
        std::fprintf(stderr, "sim_thread: campaign battle view start failed: %s\n", err.c_str());
        if (ui_.load.is_open()) ui_.load.close();  // its progress would never fill
        if (screen() == Screen::BattleLoad) flow_.on(ScreenEvent::BattleOver);
        reveal_dedicated_battle();
        return;
    }
    std::fprintf(stderr, "sim_thread: dedicated skirmish start failed (%s), falling back to inline\n", err.c_str());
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
}  // namespace alamo_game_app
