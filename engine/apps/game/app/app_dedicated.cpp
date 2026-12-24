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

void App::poll_dedicated_save() {
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if (!live || menu_.saves.dedicated_pending.empty()) return;
    std::optional<game::SaveCheckpointResult> cp = live->poll_save_checkpoint();
    if (!cp) return;
    const std::string name = std::exchange(menu_.saves.dedicated_pending, std::string());
    if (cp->cancelled) return;
    std::string path, err = cp->err;
    bool written = false;
    if (cp->ok) {
        game::GamePresentationSaveData pres;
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
        written = game::write_checkpoint_file(*cp, pres, menu_.saves.directory, name, &path, &err);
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

// #2041: a load while a dedicated campaign runs replaces it on the same host (a fresh SimOwner restores the save beside
// the running one, which resumes intact when the load fails). Skirmish hosts and replays load inline.
std::optional<bool> App::load_save_dedicated(const std::string& path, bool allow_different_data) {
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if (session_ || !live || !live->campaign_poll() || path.empty()) return std::nullopt;
    game::LoadedSessionSnapshot snap;
    bool different_data = false;
    std::string err;
    if (!live->replace_from_save(path, allow_different_data, snap, &different_data, &err)) {
        if (different_data && !allow_different_data) show_different_data_load(path, err);
        else save_message(port_text(U"The saved game could not be loaded"), err);
        return false;
    }
    if (bview_.active()) {
        consume_published_battle_streams();
        bview_.stop(gpu_);
    }
    if (screen() == Screen::Battle) flow_.on(ScreenEvent::BattleOver);
    session_ui_.admission.session_generation = live->session_generation();
    session_ui_.live_story.pending.reset();  // #2061: the loaded session reports its own pause and fast mode
    session_ui_.admission.selection.reset();
    session_ui_.panels.clear_route();
    session_ui_.orders.set_selection({});
    GalacticView::StartInfo start;
    if (game::dedicated_campaign_galactic_start(*live, start)) gview_.attach_from_info(start);
    session_ui_.story_feedback().set_active_context(session_ui_.admission.session_generation, live->mode_instance(), false);
    drain_live_story(*live);
    dedicated_session_started(&snap);
    controls_.hotkeys.set_paused(pause_requested_now());  // a save taken while paused loads paused, as inline enter_session
    menu_.saves.entered(path, true);
    if (snap.loaded_with_different_data)
        control().notes.push_back("loaded with different data: " + path + " (continuing an outdated save on a newer mod version is not supported)");
    live->begin_run(clock_ns(t0_));  // #2064
    if (!snap.in_battle) audio_.music(MusicScene::Galactic, start.local_faction);  // a battle save: its battle-enter
    std::printf("saves: loaded %s on the dedicated sim thread (generation %" PRIu64 ", %s)\n", path.c_str(),
                session_ui_.admission.session_generation, snap.in_battle ? "battle" : "galaxy");
    return true;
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
    entry.autosave = enter.from_save && !menu_.saves.directory.empty() &&
                     menu_.saves.loaded_path == save_path(menu_.saves.directory, kAutoSaveName);
    entry.linked = enter.linked;
    entry.presentation_a = enter.presentation_a;
    entry.presentation_b = enter.presentation_b;
    // #998: the linked overlay applies once this battle (counted when its view starts) is visible
    const auto start = session_ui_.transition.story_start(entry, totals_.battles + 1);
    story_.linked().begin(start.input_block, enter.battle_frame);
    if (enter.autosave_written) ui_.front.refresh_saves();  // the owner's battle-entry [AutoSave]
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
    const auto hc = pub ? published_hud_copy(*pub) : nullptr;
    if (!hc) return;
    std::vector<uint32_t> auth(hc->selection().begin(), hc->selection().end());
    std::sort(auth.begin(), auth.end());
    if (session_ui_.admission.selection.on_published_tick(pub->timing.tick, auth))
        session_ui_.orders.set_selection(session_ui_.admission.selection.selection());
#endif
}
}  // namespace alamo_game_app
