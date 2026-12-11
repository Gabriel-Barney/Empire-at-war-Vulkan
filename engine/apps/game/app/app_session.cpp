// alamo_game App: attract demo, movies, story steps, session / battle flow (split from game_main.cpp).
#include "game_app.hpp"
#include "options_pages.hpp"  // new_game_fleet_groups

#include <cstdio>

#include "alamo/audio/audio_system.hpp"

namespace alamo_game_app {

SaliencyFeatures App::saliency_features(const render::SnapshotObject& o, float size, const SaliencyTargets& targets,
                                        const sim::BattleReadView& view) const {
    return {size, data_.types.get_float(o.type, "AI_Combat_Power"), o.position.x, o.position.y,
            o.health, targets.count(o.id), view.movement_speed(o.id)};
}

void App::show_menu_after_intro() {
    flow_.on(ScreenEvent::MainMenu);
    open_main_menu();
}

// --- OI host: the main-menu attract demo (attract_mode.hpp, legacy docs/re/MAIN_MENU_BACKGROUND.md) ---
// 0xc58e0: the main menu opens - with Main_Menu_Demo_Attract_Mode (or --attract) the demo starts now, or the running one
// gets its map-cycle check. Scripted runs start the demo from their own steps (their frame-driven runs stay machine
// independent and their sessions stay the scripted ones).
void App::open_main_menu() {
    ui_.front.show_main_menu();
    // GALAXY_MAP_PRESENTATION §5: the version line on the menu backdrop. [port] fixed text: the retail version number
    // (FoC 1.121) and the port's build tag, so screenshots stay machine independent.
    ui_.gui.set_version_text(U"V 1.121 alamo");
    audio_.music(MusicScene::MainMenu);
    const bool first = first_menu_;
    first_menu_ = false;
    if (!script_.empty()) return;
    const AttractController::Request r = attract_.menu_opened(now_s_, opt_.attract);
    if (r == AttractController::Request::None) return;
    if (!start_attract_map()) {
        attract_.stop();
        return;
    }
    if (first) fade_state_ = 1;
}

// Per frame (0x22c50): input (keys, buttons, wheel, mouse motion) refreshes the idle clock and never stops the demo;
// idle past Start_Timeout = the demo's tactical pause (step_sim); the map cycles after its delay once the user idles.
bool App::attract_step(const ui::InputFrame& raw) {
    const bool moved = raw.mouse_x != last_mouse_x_ || raw.mouse_y != last_mouse_y_;
    last_mouse_x_ = raw.mouse_x;
    last_mouse_y_ = raw.mouse_y;
    if (!script_.empty() || bench_active() || !attract_.armed()) return false;  // BM2a: no attract demo
    const bool input = raw.keys_pressed != ui::KeySet{} || raw.buttons_pressed != 0 || raw.wheel != 0.0f || moved;
    using D = AttractController::Dialogs;
    const D dialogs = ui_.gui.find("IDD_MAIN_MENU_DIALOG") ? D::MainMenu : ui_.gui.top() ? D::Other : D::None;
    if (attract_.update(now_s_, input, dialogs) == AttractController::Request::None) return false;
    if (start_attract_map()) return true;
    stop_attract();
    return false;
}

// The demo session (0x22f10): a space skirmish with no human - the players of faction indices 0 and 6 (FoC: Rebel /
// BasicRebel and Underworld / AI_Player_Underworld; GameSession picks them) - on the controller's map. EaW .rec entries (Gabriel 2026-10-28): the recording is not replayed;
// its header names the map ([port] scan, attract_rec_map) and the same live demo runs there; no map path -> the entry is
// skipped with a warning. [port] fallback: the first space skirmish map when the entry does not load as a space map.
bool App::start_attract_map() {
    SessionChoice c;  // make_session_spec's Attract kind (seed + start count, frames past the cycle, no end hold)
    c.kind = GameKind::Attract;
    c.attract_start = attract_.starts();
    c.attract_cycle_seconds = attract_.cycle_delay();
    // no slot factions - the demo's sides are faction indices (GameSession, 0x22f10); empty slots take the data's
    // default_skirmish_faction for the scaffolding galaxy.
    std::vector<std::string> maps;
    std::string entry = attract_.map();
    if (is_attract_recording(entry)) {
        std::vector<uint8_t> bytes;
        const std::string names[] = {"Recordings\\" + entry, "Data\\Recordings\\" + entry, entry};
        bool read = false;
        for (const std::string& n : names)
            if (!read && data_.files->read(n, bytes)) read = true;
        const std::string m = read ? attract_rec_map(bytes) : std::string();
        if (m.empty()) std::fprintf(stderr, "[warn] attract: %s: %s - entry skipped\n", entry.c_str(), read ? "no map path in the header" : "not found");
        entry = m;
    }
    if (!entry.empty()) maps.push_back(entry);
    const std::vector<std::string> space = skirmish_space_maps(data_);
    if (!space.empty() && (maps.empty() || maps.front() != space.front())) maps.push_back(space.front());
    for (const std::string& m : maps) {
        c.map = m;
        if (start_session(make_session_spec(c, session_options()))) {
            ++attract_runs_;
            demo_shot_t0_ = -1.0;
            audio_flags();
            std::printf("attract: demo on %s (start %" PRIu64 ")\n", m.c_str(), attract_.starts());
            return true;
        }
    }
    return false;
}

// 0x22bf0: the demo game ends; the dialogs, the menu music and screen() are the caller's.
void App::stop_attract() {
    attract_.stop();
    if (demo_session()) end_session();
    fade_state_ = 0;
    audio_flags();
}

// [port] The original films the demo with the in-game cinematic camera ("interesting object" shots, combat shots first;
// shot logic untraced, legacy docs/re/MAIN_MENU_BACKGROUND.md §3.1 step 8; a code-driven camera, no camera data in the map or the demo's
// Lua). Stand-in [M]: 8 s shots, each on the next live combat unit (ascending id, cycling); the camera keeps a side view of
// that hull (attract_mode.hpp demo_shot_yaw_deg: playtest 3 t14, hulls were seen nose-on), pitch 35, the tactical zoom stays.
// Presentation only (wall time).
void App::demo_camera() {
    const sim::TacticalBattle* b = battle();
    if (!b || !bview_.active()) return;
    // [port: Gabriel 2026-12-08] Live play: the battle cam's shot chain (docs/re/BATTLE_CAM.md: Movie Mode's first pick,
    // then the interesting-object shots - chase, orbit, fly-past, static, hardpoint), the cinematic camera retail films
    // the demo with; it restarts whenever the chain runs out. Scripted runs keep the stand-in below (its shot checks).
    if (script_.empty()) {
        if (!cine_.cam.active()) {
            cine_.cam.toggle(battle_cam_gates(), battle_cam_picks());
            battle_cam_sync();
        }
        if (cine_.cam.active()) return;
    }
    const sim::LiveBattleReadView rv(*b);  // #811
    const std::vector<render::SnapshotObject>& objs = bview_.frame().objects;
    const render::SnapshotObject* target = nullptr;
    const DemoCameraTuning tune;
    for (const render::SnapshotObject& o : objs)
        if (o.id == demo_target_ && rv.has_combat_unit(o.id)) target = &o;
    if (!target || demo_shot_t0_ < 0.0 || now_s_ - demo_shot_t0_ > tune.shot_seconds) {
        std::vector<const render::SnapshotObject*> units;
        // [M] only hulls that are drawn (model, not fogged / contained / dying) and fly (no stations).
        constexpr uint8_t kNotShown = render::kSnapDying | render::kSnapBackground | render::kSnapFogHidden | render::kSnapCorpse | render::kSnapContained;
        for (const render::SnapshotObject& o : objs)
            if (o.owner >= 0 && rv.has_combat_unit(o.id) && (o.flags & render::kSnapDrawable) != 0 && (o.flags & kNotShown) == 0 &&
                rv.has_movement(o.id) && rv.movement_view(o.id).max_speed > 0.0f)
                units.push_back(&o);
        if (units.empty())
            for (const render::SnapshotObject& o : objs)
                if (o.owner >= 0 && rv.has_combat_unit(o.id)) units.push_back(&o);
        if (units.empty()) return;
        // mcx4 (MCX4_T11_T12_RE_ANSWERS §C2): the interesting object by the Saliency_* score. [port] the shown target is
        // left out while another candidate exists (variety between shots); size = the squared target radius, power =
        // the type's AI_Combat_Power, speed = the current speed (per-tick distance).
        SaliencyTargets targets;
        for (const auto* u : units) targets.observe(u->id, rv.current_target(u->id), false);
        std::vector<game::SaliencyFeatures> feats;
        std::vector<const render::SnapshotObject*> cands;
        for (const render::SnapshotObject* u : units) {
            if (units.size() > 1 && u->id == demo_target_) continue;
            const float r = rv.target_radius(u->id);
            feats.push_back(saliency_features(*u, r * r, targets, rv));
            cands.push_back(u);
        }
        const size_t pick = game::saliency_pick(feats, saliency_);
        target = pick < cands.size() ? cands[pick] : units[demo_shots_ % units.size()];
        ++demo_shots_;
        demo_target_ = target->id;
        demo_shot_t0_ = now_s_;
        demo_stats_.run = 0;
        if (demo_side_view_) demo_yaw_ = demo_side_yaw_deg(target->facing.x, target->facing.y, bview_.camera().yaw_deg());  // a cut
    }
    ui::TacticalCameraController& cam = bview_.camera();
    cam.jump_to({target->position.x, target->position.y, target->position.z});
    if (demo_side_view_) {
        demo_yaw_ = demo_shot_yaw_deg(demo_yaw_, target->facing.x, target->facing.y, static_cast<float>(now_s_ - demo_shot_t0_), dt_, tune);
        cam.set_yaw_deg(demo_yaw_);
        cam.set_pitch_deg(tune.pitch_deg);
    } else {
        cam.rotate(4.0f * dt_, 0.0f);
    }
    cam.step(dt_);
    // Statistics of what the camera now shows (view direction from the pose, so the yaw convention is checked too).
    const ui::CameraParams cp = cam.params(16.0f / 9.0f);
    const float vx = cp.target.x - cp.eye.x, vy = cp.target.y - cp.eye.y, vl = std::sqrt(vx * vx + vy * vy);
    if (vl < 1e-3f) return;
    const float yaw_now = std::atan2(vx, vy) * (180.0f / 3.14159265f);
    ++demo_stats_.frames;
    if (demo_view_alignment(yaw_now, target->facing.x, target->facing.y) > 0.866f) {
        ++demo_stats_.target_nose_on;
        demo_stats_.longest_run = std::max(demo_stats_.longest_run, ++demo_stats_.run);
    } else {
        demo_stats_.run = 0;
    }
    for (const render::SnapshotObject& o : objs) {
        if (o.owner < 0 || !rv.has_combat_unit(o.id)) continue;
        const float dx = o.position.x - cp.target.x, dy = o.position.y - cp.target.y;
        if (dx * dx + dy * dy > cam.distance() * cam.distance()) continue;  // roughly what is on screen
        ++demo_stats_.hulls;
        if (demo_view_alignment(yaw_now, o.facing.x, o.facing.y) > 0.866f) ++demo_stats_.hulls_nose_on;
    }
}

bool App::menu_dialog_open() const {
    static constexpr const char* kMenuDialogs[] = {
        "IDD_GAME_OPTIONS_DIALOG",       "IDD_IN_GAME_OPTIONS_DIALOG",   "IDD_AUDIO_OPTIONS_DIALOG",   "IDD_VIDEO_OPTIONS_DIALOG",
        "IDD_ADVANCED_VIDEO_OPTIONS_DIALOG", "IDD_GAMEPLAY_OPTIONS_DIALOG", "IDD_SAVE_GAME_DIALOG",      "IDD_LOAD_GAME_DIALOG",
        "IDD_DIALOG_BOX_QUIT_CONFIRM",   ui::kPortControlsDialog};
    for (const char* n : kMenuDialogs)
        if (ui_.gui.find(n)) return true;
    for (const std::string& n : ui_.gui.open_names())
        if (n.rfind("IDD_KEYBOARD_OPTIONS_DIALOG", 0) == 0) return true;
    return false;
}

// Audio game-state flags (GameAudioHost::set_flags): modal = a modal GUI dialog has the focus; attract = the attract demo
// runs (it also sets the SFX GUI-only flag, #226).
void App::audio_flags() {
    audio_.set_flags(ui_.gui.has_focus(), attract_.running());
    // #50 t08 gate 5: a tutorial player (story reward TUTORIAL_PLAYER) hears no HUD VO in a battle.
    bool tutorial = false;
#ifdef ALAMO_SIM_HAVE_STORY
    if (screen() == Screen::Battle && session_)
        if (const sim::StorySession* story = session_->host().story()) {
            const std::vector<int32_t>& marked = story->tutorial().marked_players;
            tutorial = std::find(marked.begin(), marked.end(), local_player()) != marked.end();
        }
#endif
    audio_.set_tutorial_player(tutorial);
}

void App::story_lua_log() {
#ifdef ALAMO_SIM_HAVE_STORY
    const sim::StorySession* story = session_ ? session_->host().story() : nullptr;
    if (!story) {
        story_lua_seen_ = 0;
        return;
    }
    const std::vector<std::string>& msgs = story->lua_messages();
    if (story_lua_seen_ > msgs.size()) story_lua_seen_ = 0;  // a new session
    for (; story_lua_seen_ < msgs.size(); ++story_lua_seen_) std::fprintf(stderr, "[story lua] %s\n", msgs[story_lua_seen_].c_str());
#endif
}

// The Lua presentation's camera is cinematic (listener at the camera, legacy docs/re/AUDIO.md §1.2).
bool App::presentation_cinematic() const {
#ifdef ALAMO_SIM_HAVE_STORY
    sim::StorySession* story = session_ ? session_->host().story() : nullptr;  // unique_ptr: non-const pointee
    const lua::PresentationLog* log = story ? story->presentation() : nullptr;
    return log && log->state().camera == lua::CameraMode::Cinematic;
#else
    return false;
#endif
}
// --- end OI host ---

// ---- Bink movies (game_movies.hpp): the intro / logo movies before the main menu (skippable with Esc / Space / click) ----
bool App::next_movie() {
    std::string err;
    if (!movies_available(&err)) {
        std::fprintf(stderr, "movies skipped: %s\n", err.c_str());
        return false;
    }
    while (movie_index_ < opt_.movies.size()) {
        const std::string& name = opt_.movies[movie_index_++];
        if (full_movie_.open(data_, audio_, name, false, &err)) {
            std::printf("movie: %s (%s)\n", name.c_str(), full_movie_.audio_clock() ? "audio clock" : "wall clock");
            return true;
        }
        std::fprintf(stderr, "movie %s: %s\n", name.c_str(), err.c_str());
    }
    return false;
}

void App::stop_movies() {
    full_movie_.stop(audio_);
    advisor_movie_.stop(audio_);
    gpu_.hud.clear_image_page(kMoviePage);
    gpu_.hud.clear_image_page(kAdvisorPage);
}

void App::movie_step() {
    // Movies.xml Cannot_Skip: the skip keys do nothing for that movie. legacy docs/re/UI.md §4.2: while a movie plays only Esc / Space skip
    // (a mouse click does not).
    const bool skip = !full_movie_.cannot_skip() && (input_.key_pressed(ui::vk::kEscape) || input_.key_pressed(ui::vk::kSpace));
    const bool playing = full_movie_.update(dt_, gpu_.hud, kMoviePage);
    if (playing && !skip) return;
    full_movie_.stop(audio_);
    if (next_movie()) return;
    gpu_.hud.clear_image_page(kMoviePage);
    show_menu_after_intro();
}

#ifdef ALAMO_SIM_HAVE_STORY
// Galactic Lua Attach_Particle_Effect on a planet (lua::ParticleEffectRequest; binding-consumer:
// GameObjectWrapper.Attach_Particle_Effect). The effect is an object of the PARTICLE type attached to the planet: its
// Galactic_Model_Name plays at the planet (at the bone when its model has it) until Particle_Lifetime_Frames run out.
// The EaWX influence service of Thrawn's Revenge draws its influence heart and bar (Display_Influence_N), its unrest
// marks and the owner's emblem this way on every owned planet. Requests made while the map has no planets yet (the GC's
// first frames) wait for it; tactical requests are the battle's (GameRender, snapshot_lua_effects).
void App::galactic_lua_particles(const lua::PresentationLog& log) {
    const std::vector<lua::ParticleEffectRequest>& fx = log.particle_effects();
    if (fx.empty() || fx.back().seq < lua_fx_seq_) return;
    const galactic::GalacticSim* g = session_ ? session_->galaxy() : nullptr;
    const bool galactic = g && !session_->battle() && screen() == Screen::Galactic;
    if (galactic && gview_.frame().planets.empty()) return;  // the map is not built yet: keep the requests
    for (const lua::ParticleEffectRequest& r : fx) {
        if (r.seq < lua_fx_seq_) continue;
        lua_fx_seq_ = r.seq + 1;
        if (!galactic || r.object <= 0 || r.type_name.empty()) continue;
        bool planet = false;
        for (const render::GalacticPlanetSnap& p : gview_.frame().planets)
            if (p.id == static_cast<objects::ObjectId>(r.object)) {
                planet = true;
                break;
            }
        if (!planet) continue;
        int32_t life = 30;  // [port] a type without Particle_Lifetime_Frames: one second, as the ability particles
        const objects::TypeIndex t = data_.types.resolve_name(r.type_name);
        if (t != objects::kNone && t < data_.types.size())
            if (const int32_t l = data_.types.get(t, objects::tags::Particle_Lifetime_Frames); l > 0) life = l;
        std::vector<std::string> bones;
        if (!r.bone.empty()) bones.push_back(r.bone);
        if (gview_.spawn_planet_particle(r.type_name, static_cast<uint32_t>(r.object), bones, life, now_s_, true)) ++lua_planet_fx_;
    }
}
#endif

// Lua presentation ops of the story VMs (lua::PresentationLog, read between ticks): Play_Bink_Movie -> the full-screen
// slot, or the HUD advisor slot for *_LOOP* movies [port]; Stop_Bink_Movie stops both; the audio ops go to GameAudio
// (apply_presentation_audio). The script's movie block finishes on sim frames (movie_frames), not on playback.
void App::lua_presentation() {
#ifdef ALAMO_SIM_HAVE_STORY
    sim::StorySession* story = session_ ? session_->host().story() : nullptr;
    lua::PresentationLog* log = story ? story->presentation() : nullptr;
    if (!log) return;
    script_cinematic_frame();  // a new battle forgets the last one's cinematic state
    for (const lua::PresentationEvent& e : log->events()) {
        if (e.seq < lua_seq_) continue;
        lua_seq_ = e.seq + 1;
        script_cinematic_event(e);  // mcx6 t05
        if (e.op == lua::PresentationOp::PlayBinkMovie && !e.args.empty()) {
            const std::string& name = e.args.front().text;
            const std::string up = ascii_upper(name);
            std::string err;
            MovieSlot& slot = up.find("_LOOP") != std::string::npos ? advisor_movie_ : full_movie_;
            if (!slot.open(data_, audio_, name, &slot == &advisor_movie_, &err)) std::fprintf(stderr, "Lua movie %s: %s\n", name.c_str(), err.c_str());
        } else if (e.op == lua::PresentationOp::StopBinkMovie) {
            stop_movies();
        } else if (e.op == lua::PresentationOp::GameMessage || e.op == lua::PresentationOp::RemoveAllText ||
                   e.op == lua::PresentationOp::ObjectHighlight || e.op == lua::PresentationOp::ObjectHighlightSmall) {
            story_present_lua(e);  // ui2
        } else if (e.op == lua::PresentationOp::ActivateRetryDialog) {  // mission lost: IDD_RETRY_DIALOG
            // Retry ("Load autosave") loads [AutoSave], written when the battle began (handle_screen_actions).
            if (screens_.show_retry()) ++retry_boxes_;
        }
        story_script_event(e);  // fades, bars, the script cinematic camera, the RTS camera moves
        if (session_->battle()) {  // the P11 input block's hand-over (story_ui.hpp)
            using Op = lua::PresentationOp;
            if (e.op == Op::LockControls || e.op == Op::StartCinematicMode || e.op == Op::EndCinematicMode ||
                e.op == Op::StartCinematicCamera || e.op == Op::EndCinematicCamera)
                linked_ui_.script_controls();
        }
    }
    audio_.apply_presentation(log->events(), &lua_audio_seq_);
    galactic_lua_particles(*log);
    {  // Cinematic_Hyperspace_In arrival sounds due this frame (0x5c9a80 timer 45: delay + 20 frames after the call)
        const sim::TacticalBattle* b = battle();
        const sim::TacticalMode* tm = session_->host().modes().top_tactical();
        if (b && tm) {
            std::vector<objects::ObjectId> due;
            session_->script_cinematics().take_arrival_sfx(b->frame(), due);
            const objects::ObjectStore& st = tm->primary();
            for (const objects::ObjectId id : due) {
                const objects::ObjectHandle h = st.find(id);
                if (st.alive(h)) audio_.cinematic_arrival(static_cast<uint64_t>(id), st.owner(h), st.position(h));
            }
        }
    }
#ifdef ALAMO_UI_HAVE_LUA
    // HUD_GAPS §5.2: Lua GUI_Component_* (mods only; vanilla ships no GUI scripts) override the HUD's own state. The log
    // only grows within a story: the calls past the ones already applied go to the current screen's HUD.
    if (log->events().size() != gui_log_events_) {
        gui_log_events_ = log->events().size();
        std::vector<ui::GuiScriptCall> calls;
        ui::gui_script_calls(*log, calls);
        if (calls.size() < gui_calls_seen_) gui_calls_seen_ = 0;
        if (calls.size() > gui_calls_seen_) {
            ui::HudButtons& buttons = screen() == Screen::Battle ? ui_.tactical_hud.buttons() : ui_.galactic_hud.buttons();
            std::vector<std::string> errs;
            gui_calls_applied_ += ui::apply_gui_scripts(std::span<const ui::GuiScriptCall>(calls).subspan(gui_calls_seen_), ui_.components,
                                                        buttons, &ui_.text, now_s_, &errs);
            for (const std::string& er : errs) std::fprintf(stderr, "Lua GUI: %s\n", er.c_str());
            gui_calls_seen_ = calls.size();
        }
    }
#endif
#endif
}
#ifdef ALAMO_SIM_HAVE_STORY
// mcx6 t05 (legacy docs/re/MCX6_T05_CINEMATIC_BINDINGS.md): a new battle (another TacticalBattle, or its frame went back: a load)
// starts with no cinematic arrival or cleanup state.
void App::script_cinematic_frame() {
    const sim::TacticalBattle* b = battle();
    if (!b) return;
    if (b != cine_battle_ || b->frame() < cine_frame_) session_->script_cinematics().reset();
    cine_battle_ = b;
    cine_frame_ = b->frame();
}

// one Lua presentation event of the running battle (read between ticks; presentation only, rule 3).
//   Cinematic_Hyperspace_In(delay)  space battles (0x574e50 is space-only): the model hidden until delay + 10 frames, the
//                                   arrival sound at delay + 20 (lua_presentation, take_arrival_sfx). [port] The ship is
//                                   not moved in from its hyperspace start point (the port's reinforcement arrivals are
//                                   not either), and the locomotor checks of 0x574e50 are not made.
//   Do_End_Cinematic_Cleanup()      nothing here: the objects the sim suspended (the binding, bind_presentation.cpp; the
//                                   saved ScriptObjectState::end_cinematic_suspended) are hidden for the rest of the battle
//                                   by GameSession::script_hidden (CampaignBattles::end_cinematic_hidden), across a load too.
//   Play_Cinematic_Engine_Flyby()   the type's SFXEvent_Ambient_Moving attached to the object (0x57ea50).
void App::script_cinematic_event(const lua::PresentationEvent& e) {
    using Op = lua::PresentationOp;
    using Kind = lua::PresentationArg::Kind;
    const sim::TacticalBattle* b = battle();
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    if (!b || !tm) return;
    const objects::ObjectStore& st = tm->primary();
    game::ScriptCinematics& sc = session_->script_cinematics();
    switch (e.op) {
        case Op::ObjectCinematicHyperspaceIn:
            if (b->is_space() && e.args.size() >= 2 && e.args[0].kind == Kind::Object && e.args[1].kind == Kind::Number)
                sc.hyperspace_in(e.args[0].id, static_cast<int32_t>(e.args[1].number), b->frame());
            break;
        case Op::ObjectPlayCinematicEngineFlyby: {
            if (e.args.empty() || e.args[0].kind != Kind::Object) break;
            const objects::ObjectHandle h = st.find(e.args[0].id);
            if (st.alive(h))
                audio_.cinematic_engine_flyby(st.object_types(), st.type(h), static_cast<uint64_t>(e.args[0].id), st.position(h));
            break;
        }
        default: break;
    }
}
#endif

// L1/S4 wave 1 (story_ui.hpp): this frame's UI notifications -> GameSession::notify_story_ui (a command; port_event hands
// it to StorySession::notify_ui at the next command phase, so a replay sees the same story). Galactic screen: the
// observed state (selection - a selected fleet with its member units [inferred: Param1 names unit types] -, selected
// planet, camera zoom, open corruption panel) and the HUD clicks (galactic_input). Battle screen with a tactical plot set
// (tactical_story): the selection (battle-store ids) and the tactical HUD clicks (battle_input) as `tactical`
// notifications, which the sim routes to the tactical plot set; speech ends raised then are `tactical` too (the sim also
// routes them to the galactic sets). Movie ends, the battle-end screen's close and a lost mission are raised in any mode
// (to the galactic plot sets). Nothing is sent without a story session.
// L1/S4 wave 1: the media of story rewards fired since the last frame by every loaded plot set (#1044: story_plot_presented; galactic sets in set
// order, then the tactical set; firing order within a set): START_MOVIE (Reward_Param1) -> the full-screen movie slot,
// whose end raises STORY_MOVIE_DONE with the movie name (a movie that cannot be opened ends at once [port]: MOVIE_DONE has
// no timeout); MULTIMEDIA (Reward_Param8) -> GameAudioHost::speech, whose end (AudioSystem::on_speech_done) raises
// STORY_SPEECH_DONE (a speech that cannot play has no end: its 60 s Timeout fires nothing, legacy docs/re/STORY.md §8 item 4); MULTIMEDIA Reward_Param9 *_Loop -> the advisor slot
// (Movie_galactic / Movie_tactical) until STOP_COMMANDBAR_MOVIE (FIXPASS_GALACTIC §4.2). Presentation only: the sim sees the
// ends through the recorded story UI commands. ui2: the presentation rewards (text, pointers, locks, camera, hints) go through
// story_present_reward; any MULTIMEDIA / SPEECH / COMMANDBAR_MOVIE movie or speech is a cue here.
void App::story_reward_step() {
#ifdef ALAMO_SIM_HAVE_STORY
    sim::StorySession* story = session_ && !demo_session() ? session_->host().story() : nullptr;
    if (!story) {
        reward_cursor_.clear();
        reward_tac_model_ = nullptr;
        reward_tac_cursor_ = 0;
        if (story_present_story_) {  // the story ended with its session: the presenter's text, locks and pointers go
            story_present_.reset();
            story_present_story_ = nullptr;
        }
        return;
    }
    // modc t45 (STORY_REWARDS_GALACTIC §2.1, retail 0x44a3f0): a LOAD_CAMPAIGN request ends the running game (no end
    // screen) and starts the campaign it names, on the next frame.
    if (std::optional<sim::StoryLoadCampaign> lc = story->take_load_campaign()) {
        load_story_campaign(*lc);
        return;
    }
    if (story_present_story_ != story) {  // a new story session
        story_present_.reset();
        story_present_setup();
        story_present_story_ = story;
        // A loaded save has its fired rewards already. Retail saves the locks, the advisor switch and the screen text with the
        // HUD; the port saves the presenter in the game chunk (v2) and reads it back here. A save without it (v1)
        // feeds the rewards whose state lasts again (StoryPresenter::is_lasting_reward); text, pointers, forced clicks, speech
        // and camera moves are not replayed then [port]. A new game presents what its story fired before this first look
        // (#1385: the opening events fire on the first story service), through the scan below.
        const bool from_save = !loaded_save_.empty();
        const bool restored = from_save && story_present_restore();
        reward_cursor_.assign(story->plot_set_count(), 0);
        std::vector<const lua::StoryFired*> replay;
        for (size_t set = 0; set < story->plot_set_count(); ++set) {
            const std::vector<lua::StoryFired>& fired = story->model(set).fired();
            reward_cursor_[set] = story_first_reward(from_save, fired.size());
            if (!from_save || restored || !story_plot_presented(story->plot_set_player(set))) continue;
            for (const lua::StoryFired& f : fired)
                if (StoryPresenter::is_lasting_reward(f.reward_type)) replay.push_back(&f);
        }
        std::stable_sort(replay.begin(), replay.end(), [](const lua::StoryFired* a, const lua::StoryFired* b) { return a->frame < b->frame; });
        for (const lua::StoryFired* f : replay) story_present_reward(*f, 0);  // in firing order across the plot sets
        // A restored presenter already holds what a loaded story battle's tactical plot fired: its rewards are not fed again
        // (text, flashes and camera commands would repeat). Without the saved state they are, as before.
        if (const lua::StoryModel* tac = story->tactical_model(); restored && tac) {
            reward_tac_model_ = tac;
            reward_tac_battle_ = battles_seen_;
            reward_tac_cursor_ = tac->fired().size();
        }
    }
    std::vector<StoryMediaCue> cues;
    auto scan = [&](const lua::StoryModel& m, size_t& cursor, uint8_t mode) {
        const std::vector<lua::StoryFired>& fired = m.fired();
        if (cursor > fired.size()) cursor = fired.size();
        for (; cursor < fired.size(); ++cursor) {
            const lua::StoryFired& f = fired[cursor];
            story_present_reward(f, mode);  // the presentation rewards (text, pointers, locks, camera, advisor)
            if (!story_reward_media_handles(f.reward_type)) continue;  // the media rewards' own table
            std::vector<std::string> params;
            for (const lua::StoryParam& p : f.reward_params) params.push_back(p.text);
            story_reward_media(f.reward_type, params, cues);
        }
    };
    reward_cursor_.resize(story->plot_set_count(), 0);
    for (size_t set = 0; set < story->plot_set_count(); ++set) {
        if (story_plot_presented(story->plot_set_player(set))) scan(story->model(set), reward_cursor_[set], 0);
        else reward_cursor_[set] = story->model(set).fired().size();
    }
    const lua::StoryModel* tac = story->tactical_model();
    if (tac != reward_tac_model_ || battles_seen_ != reward_tac_battle_) {
        // [inferred] a talking head left by a tactical plot ends with its battle (its STOP_COMMANDBAR_MOVIE can no longer fire).
        if (reward_tac_model_ && !story_movie_) {
            advisor_movie_.stop(audio_);
            gpu_.hud.clear_image_page(kAdvisorPage);
        }
        reward_tac_model_ = tac;
        reward_tac_battle_ = battles_seen_;
        reward_tac_cursor_ = 0;
    }
    if (tac && story_plot_presented(story->tactical_player())) scan(*tac, reward_tac_cursor_, bview_.space() ? 1 : 2);
    story_present_frame();
    for (const StoryMediaCue& c : cues) {
        if (c.kind == StoryMediaCue::Kind::Speech) {
            // #1479: only flush running speech when the new event actually resolves (avoids killing intro speech on an
            // unknown/sentinel cue), and fall back to SFXEvents if a mod placed the cue there.
            alamo::audio::AudioSystem* as = audio_.system();
            const bool is_speech = !as || as->database().find_speech(c.name) != alamo::audio::kNoEvent;
            const bool is_sfx = !is_speech && as && as->database().find_sfx(c.name) != alamo::audio::kNoEvent;
            if (is_speech) {
                if (as) as->stop_all_speech();  // 1.4: the speech manager is flushed first: the previous line is cut off
                audio_.speech(c.name);
                ++reward_speeches_;
            } else if (is_sfx) {
                audio_.ui(c.name);
                ++reward_speeches_;
            }
            continue;
        }
        if (c.kind == StoryMediaCue::Kind::Sfx) {  // the SFX reward (STORY_REWARDS_GALACTIC §1.22), 2D
            audio_.ui(c.name);
            continue;
        }
        if (c.kind == StoryMediaCue::Kind::AdvisorMovie || c.kind == StoryMediaCue::Kind::AdvisorStop) {
            if (story_movie_) continue;  // a random-plot offer's dialog holds the slot
            std::string err;
            if (c.kind == StoryMediaCue::Kind::AdvisorMovie) story_present_.clear_shown_hint(c.name);  // 6.2: the hint text goes first
            light_loop_ = false;  // the cue owns the advisor slot now (a COMMANDBAR_MOVIE "Light_Loop" included)
            if (c.kind == StoryMediaCue::Kind::AdvisorStop) advisor_movie_.stop(audio_);
            else if (!advisor_movie_.open(data_, audio_, c.name, c.loop, &err)) std::fprintf(stderr, "advisor movie %s: %s\n", c.name.c_str(), err.c_str());
            if (!advisor_movie_.playing()) gpu_.hud.clear_image_page(kAdvisorPage);
            continue;
        }
        // DISABLE_MOVIES skips START_MOVIE (5.17), and so does PlayModeSwitchMovies No (#725, 0x28bc10 [H]); MOVIE_DONE is
        // raised at once [port].
        // ledger: consumes GameConstants.PlayModeSwitchMovies
        if (!start_movie_plays(story_present_.movies_disabled(), data_.db.constants().get_bool("PlayModeSwitchMovies", true))) {
            story_ui_.movie_done(c.name);
            continue;
        }
        ++reward_movies_;
        std::string err;
        if (full_movie_.playing()) {  // [inferred] one full-screen movie at a time: the playing one ends first
            story_ui_.movie_done(full_movie_.name());
            full_movie_.stop(audio_);
        }
        if (!full_movie_.open(data_, audio_, c.name, false, &err)) {
            std::fprintf(stderr, "story movie %s: %s\n", c.name.c_str(), err.c_str());
            story_ui_.movie_done(c.name);
        }
    }
#endif
}

bool App::tactical_story() const {
#ifdef ALAMO_SIM_HAVE_STORY
    if (!session_ || !session_->battle()) return false;
    const sim::StorySession* story = session_->host().story();
    return story && story->tactical_model() != nullptr;
#else
    return false;
#endif
}

void App::story_ui_step() {
    story_ui_.set_battle(tactical_story());
    for (const std::string& e : audio_.take_speech_done()) {
        story_ui_.speech_done(e);  // STORY_SPEECH_DONE
        intro_movie_speech_done(e);
    }
    if (!session_ || demo_session()) {
        (void)story_ui_.take();
        return;
    }
    // retail raises "click" first thing on every left or right press in the HUD handler (there is no "right_click")
    if (input_.button(ui::Button::Left).pressed || input_.button(ui::Button::Right).pressed) story_ui_.generic("click");
    // 0x3a310 raises drag_select after a box selection that caught at least one object
    if (screen() == Screen::Battle && input_.button(ui::Button::Left).drag_ended && !orders_.selection().empty()) story_ui_.generic("drag_select");
    if (screen() == Screen::Battle && story_ui_.battle()) story_ui_.observe_battle(orders_.selection());  // battle-store ids
    if (screen() == Screen::Galactic) {
        StoryUiView v;
        const galactic::GalacticSim* g = session_->galaxy();
        for (const uint32_t id : orders_.selection()) {
            v.selection.push_back(id);
            if (!g) continue;
            const objects::ObjectHandle h = g->store().find(static_cast<objects::ObjectId>(id));
            if (g->store().alive(h) && g->fleet_of(h) != galactic::kNoFleet)
                for (const objects::ObjectHandle m : g->contents_of(h)) v.selection.push_back(static_cast<uint32_t>(g->store().id(m)));
        }
        v.planet = selected_planet_;
        v.zoomed = gview_.camera().zoomed();
        v.zoom_planet = zoom_planet_;
        if (const SpecialDialog* d = session_->special_dialog(); d && d->kind == galactic::kSpecialCorruption && corruption_.open())
            v.corruption_planet = d->planet_id;
        if (const SpecialDialog* d = session_->special_dialog()) v.special_kind = d->kind;
        if (const ui::GalacticDrag& drag = ui_.galactic_hud.drag(); drag.active) v.drag = drag.fleet_index == -1 ? 2 : 1;
        story_ui_.observe(v);
    }
    for (const sim::StoryUiNotification& n : story_ui_.take()) {
        if (bench_active()) bench_.story_pending.push_back(n);  // BM2a: sent before the next tick (bench_step_sim)
        else if (session_->notify_story_ui(n)) ++story_ui_sent_;
    }
}

void App::shutdown() {
    set_os_cursor_hidden(false);
    restore_display_mode();  // [port] the monitor mode a video option switched
    stop_movies();
    gpu_.ring.wait_idle();
    ctx_.wait_idle();
    bscen_.gpu.shutdown();  // the benchmark's GPU timer (bench_finish normally shuts it down first)
    if (bview_.active()) bview_.stop(gpu_);
    session_.reset();
    gview_.destroy();
    ui_.shutdown(gpu_);
    panel_drawer_.destroy(gpu_.renderer);
    targets_.destroy(gpu_.alloc);
    gpu_.shutdown();
    sc_.shutdown();
}

// The battle map's raw environment type (TED map-info mini 06) for audio: TacticalBattle::terrain_type forces Space (7)
// on space maps for music; the map ambience follows the raw type (#224, retail 0x364f00).
std::string_view App::battle_terrain() const {
    const sim::TacticalBattle* b = session_ ? session_->battle() : nullptr;
    return b ? GameAudioHost::terrain_name(b->map().info.counts[4]) : std::string_view();
}

std::string App::local_faction() const {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return {};
    const int32_t p = local_player();
    if (p < 0 || static_cast<size_t>(p) >= g->players().size()) return {};
    const uint32_t f = g->players()[static_cast<size_t>(p)].faction;
    return f < g->rules().factions.size() ? g->rules().factions[f].name : std::string();
}

// ------------------------------------------------------------------------------------------------ session flow
SessionOptions App::session_options() const {
    SessionOptions o;
    o.seed = opt_.seed;
    // gal1 t05 (docs/DECISIONS.md "Each new game draws its own seed"): without --seed a new game draws its seed from
    // the wall clock; smoke and bench runs keep the fixed seed so their tests stay deterministic.
    if (!opt_.seed_given && opt_.smoke.empty() && !bench_active())
        o.seed_clock = static_cast<uint64_t>(std::chrono::system_clock::now().time_since_epoch().count());
    o.battle_max_frames = opt_.battle_max_frames;
    o.fleet_groups = new_game_fleet_groups(opt_.fleet_groups, camera_);  // [port] --fleet-groups or the option (#175)
    return o;
}

bool App::start_session(const SessionSpec& spec) {
    if (!spec.attract) attract_.stop();  // 0x22bf0: a real game starts (end_session below ends the demo session)
    end_session();
    recording_ = commands::CommandRecording{};
    session_ = std::make_unique<GameSession>(data_, *js_, spec);
    // Lua Add_Dialog_Text lines (Thrawn's Revenge's mission holocron entries) read the MasterTextFile; a missing id
    // shows as itself (0x140a7bc58).
    session_->set_story_text_lookup([this](std::string_view id, std::string& out) {
        const std::u16string* t = ui_.text.find(id);
        if (!t) return false;
        out = ui::utf32_to_utf8(ui::utf16_to_utf32(*t));
        return true;
    });
    std::vector<std::string> diag;
    if (!session_->start(&diag, nullptr, &recording_)) {
        for (const std::string& d : diag) std::fprintf(stderr, "session: %s\n", d.c_str());
        session_.reset();
        return false;
    }
    loaded_save_.clear();
    // [port] #157: a new game starts with the fleet cohesion the player last chose (a loaded save keeps its battle's)
    if (!spec.attract && camera_.fleet_cohesion) session_->set_fleet_cohesion(true);
    if (!spec.attract) std::printf("session: seed %u (replay with --seed %u)\n", spec.seed, spec.seed);  // gal1 t05
    session_started(diag);
    prev_pop_used_ = 0;
    countdown_speech_seen_.clear();  // mcx4 t13
    last_approach_s_ = -1e9;
    // ui4 t08 [port]: a new campaign (not a load, a skirmish or the attract demo) plays the faction's
    // SFXEvent_GUI_Start_Campaign once it has started.
    if (spec.kind == SessionKind::Campaign && !spec.attract && galaxy()) {
        audio_.faction_sfx("SFXEvent_GUI_Start_Campaign");
        ++announcements_;
        summary_auto_open_.arm();  // [port: Gabriel] the mission holocron opens with the first chapter (galactic_screens)
    }
    return true;
}

#ifdef ALAMO_SIM_HAVE_STORY
// the campaign a story LOAD_CAMPAIGN reward names replaces the running game. Retail (§2.1): the set member whose
// Starting_Active_Player is faction `side` starts as a fresh game, that faction plays (the active player [M]), difficulty =
// P3 or 1; the old game's options are kept [M]. [port] P4 (every player's tech level) is not applied (no shipped data sets it).
// An unknown campaign leaves the game running (retail stores nothing then).
void App::load_story_campaign(const sim::StoryLoadCampaign& lc) {
    const data::CampaignDef* c = game::load_campaign_target(data_, lc.name, lc.side);
    if (!c) {
        std::printf("story: LOAD_CAMPAIGN %s side %d: unable to find campaign data\n", lc.name.c_str(), lc.side);
        return;
    }
    // a fresh game of the new campaign keeps the old game's options (run options, advanced game options,
    // InterventionsEnabled) - make_session_spec's StoryCampaign kind.
    const SessionSpec& old = session_->spec();
    SessionChoice choice;
    choice.kind = GameKind::StoryCampaign;
    choice.campaign = c->name;
    choice.faction = c->starting_active_player;
    choice.difficulty = lc.difficulty;
    choice.game_options = campaign_options_of(old);
    choice.interventions_off = old.interventions_off;  // mcx8 t07
    const SessionSpec s = make_session_spec(choice, session_options_of(old));
    std::printf("story: LOAD_CAMPAIGN %s side %d -> campaign %s (%s), difficulty %d\n", lc.name.c_str(), lc.side, c->name.c_str(),
                c->starting_active_player.c_str(), s.difficulty);
    ++story_campaign_loads_;
    if (!start_session(s)) {
        ctl_.notes.push_back("campaign " + c->name + " (LOAD_CAMPAIGN) did not start");
        open_main_menu();
    }
}
#endif

// The presentation side of a session that just started or was loaded (session_ is set).
void App::session_started(const std::vector<std::string>& diag) {
    const SessionSpec& spec = session_->spec();
    home_planet_ = 0;  // #295: the HUD init 0x3d3200 clears the Home key's cache on a new game and on a load
    session_->set_presentation_events(true);  // GameAudioHost::on_events in post_tick
    // [port: Gabriel] a new game (or a save from before playthroughs) starts a playthrough its saves are grouped under.
    if (session_->playthrough().empty()) {
        const int64_t now = unix_now();
        session_->set_playthrough(new_playthrough_id(now), now);
    }
    apply_gameplay_options();  // the session start reset the game speed indices (legacy docs/re/MAIN_LOOP.md §1.5)
    holo_.reset();
    // #428 (docs/re/DROID_LOG.md): retail never saves the Droid Log (a front-end global no save writer reads, cleared by
    // 0x9da90 on the front-end screens), so each session starts with it empty. [port] A load started inside a game
    // empties it too; retail keeps the old rows [M].
    droid_rows_.clear();
    droid_row_colors_.clear();
    planet_map_open_ = false;  // the planet map and its marker cache start fresh per session
    planet_map_planet_ = 0;
    planet_map_markers_.clear();
    map_marker_sent_.clear();
    story_cursor_ = 0;
    corruption_speech_seen_ = 0;  // #62 t05: a new battles host
    hologram_reset();  // #331
    story_ui_.reset();  // L1/S4 wave 1: a new session's UI state
    reward_cursor_.clear();  // ... and its story reward media from the start
    story_present_story_ = nullptr;  // the presenter starts afresh (a reused story address must not keep the old locks)
    // every save carries the presenter (game chunk v2); a story session reads it back in story_reward_step, a
    // loaded game without a story here.
    session_->set_presentation_writer([this](ByteWriter& w) { story_present_.write(w, now_s_); });
    // #1003 (GALACTIC_DIALOGS §5.1.1): the build tab is saved with the game; a loaded game re-applies it silently.
    session_->set_build_tab_source([this] { return ui_.galactic_hud.build_space_tab(); });
    if (session_->loaded()) ui_.galactic_hud.restore_build_tab(session_->loaded_build_tab_space());
    // #1014: the story fade and bars too; a loaded game's come back after the mode check of the screen it returns to
    // (story_script_mode_check, which clears them on the load's screen change).
    session_->set_overlay_writer([this](ByteWriter& w) { story_overlay_write(w); });
    story_overlay_pending_ = session_->loaded() ? session_->take_loaded_overlay() : std::nullopt;
    story_overlay_screen_ = session_->in_battle() ? Screen::Battle : Screen::Galactic;
    if (session_->loaded() && !session_->story_running()) {
        story_present_.reset();
        story_present_restore();
    }
    reward_tac_model_ = nullptr;
    reward_tac_cursor_ = 0;
    zoom_planet_ = 0;
    battle_plots_.clear();
    tally_ = {};
    campaign_over_ = choice_open_ = auto_pending_ = battle_end_auto_ = false;
    end_movies_.clear();
    battle_view_pending_ = false;
    load_intro_frames_ = 0;
    end_battle_dolly();  // #1250
    battle_place_.clear();
    prompt_ = {};
    ar_log_seen_ = 0;
    holocron_chapters_.clear();
    holocron_flash_ = story_summary_open_ = false;
    summary_auto_open_.disarm();
    summary_entry_ = 0;
    summary_rows_.clear();
    story_scripts_.clear();  // the new session's plots ask for their dialog scripts again (sync_story_scripts)
    story_loads_ = {};
    screen_lines_.clear();
    orders_ = ui::OrderTranslator{};
    orders_.set_selection({});
    last_submit_frame_ = 0;
    hotkeys_.set_paused(false);  // OI host: a new session starts unpaused (the Pause hotkey's first press pauses)
    if (spec.attract) {  // OI host: the demo runs behind the main menu - the menu, its faction and backdrop stay
        flow_.on(ScreenEvent::MainMenu);
        std::printf("session: attract demo %s\n", spec.skirmish_map.c_str());
        for (const std::string& d : diag) std::printf("  session: %s\n", d.c_str());
        return;
    }
    gui_calls_seen_ = gui_log_events_ = 0;  // a new story log
    ui_.galactic_hud.buttons().reset_script_state();  // and no Lua GUI overrides from the last game
    ui_.tactical_hud.buttons().reset_script_state();
    hp_flash_.clear();
    hover_ship_ = 0;
    hud_hardpoints_.clear();
    hud_hp_refs_.clear();
    ui_.set_faction(local_faction(), data_.rules.constants.good_side_name, data_.rules.constants.evil_side_name);
    {  // #727 (HUD update 0x30c3b0 [H]): the local faction's Alternate_Icon_Prefix picks the faction's icon variants.
        std::string_view prefix;
        if (const uint32_t fi = data_.rules.find_faction(local_faction()); fi < data_.rules.factions.size())
            prefix = data_.rules.factions[fi].xml_text("Alternate_Icon_Prefix");  // ledger: consumes Faction.Alternate_Icon_Prefix
        ui_.atlas.set_alternate_prefix(prefix);
    }
    ui_.gui.close_all();
    ui_.gui.set_backdrop({});  // the front end's backdrop (FrontEnd::show_main_menu) is not drawn in game
    ui_.front.set_in_game(true);
    if (const galactic::GalacticSim* g = session_->galaxy()) gview_.attach(*g, local_player());
    sync_simplified_colors();  // #468: before the first capture
    gview_.capture(session_->host());
    if (spec.kind == SessionKind::Campaign) {
        flow_.on(ScreenEvent::CampaignStarted);
        audio_.music(MusicScene::Galactic, local_faction());
    } else {
        flow_.on(ScreenEvent::SkirmishStarted);  // the hidden skirmish galaxy runs until the battle is pushed
        // on screen before the push's blocking load; not for a save taken in the battle, which comes back
        // through begin_battle(true) with the Mission dialog (legacy docs/re/UI.md §5.1, retail 0x8dc40 clears the skirmish flag).
        if (!(session_->loaded() && session_->in_battle())) open_battle_load(kInvalidPlanet, !spec.skirmish.land);
    }
    std::printf("session: %s %s, local player %d (%s), galactic AI %s, story %s\n", spec.kind == SessionKind::Campaign ? "campaign" : "skirmish",
                spec.kind == SessionKind::Campaign ? spec.campaign.c_str() : spec.skirmish_map.c_str(), local_player(), local_faction().c_str(),
                session_->galactic_ai_running() ? "on" : "off (stand-in)", session_->story_running() ? "on" : "off");
    if (session_->loaded())
        std::printf("  session: loaded from %s at tick %" PRIu64 "%s\n", loaded_save_.c_str(), session_->host().frame(),
                    session_->pause_requested() ? " (paused)" : "");
    for (const std::string& d : diag) std::printf("  session: %s\n", d.c_str());
    // N1: a save taken during a battle comes back in it: the battle opens now (its load screen, then Begin), before any
    // tick - post_tick would only notice the pushed battle after a first tick on the galactic map / hidden skirmish galaxy.
    if (session_->in_battle()) begin_battle(session_->loaded());
}

void App::end_session() {
    pending_renames_.clear();
    if (bview_.active()) bview_.stop(gpu_);
    cinematic_reset();  // #564: the battle cam, its engine loop and the TSW shot end with the session
    if (ui_.load.is_open()) ui_.load.close();
    battle_view_pending_ = false;
    load_intro_frames_ = 0;
    end_battle_dolly();  // #1250
    hologram_reset();  // #331 its talking head ends with the session
    if (light_loop_held()) {  // the HUD's Light_Loop ends with the session (light_loop_step no longer runs)
        advisor_movie_.stop(audio_);
        gpu_.hud.clear_image_page(kAdvisorPage);
    }
    light_loop_ = false;
    if (campaign_over_) {  // #725: the campaign-end movie chain (the looping Credits) ends with the session
        end_movies_.clear();
        full_movie_.stop(audio_);
        gpu_.hud.clear_image_page(kMoviePage);
    }
    story_overlay_pending_.reset();  // #1014: a loaded game's fade / bars not yet restored go with it
    story_start_pending_.reset();    // #998: and a story link's start fade / bars not yet applied
    session_.reset();
    ui_.front.set_in_game(false);
}

void App::begin_battle(bool from_save) {
    const sim::TacticalBattle* b = session_->battle();
    ++battles_seen_;
    win_banner_set_ = false;  // a new battle has no banner yet
    reserve_seen_ = b ? b->reserves(local_player()).size() : 0;
    capture_owner_seen_.clear();  // mcx4 t14
    reinforce_regions_.clear();   // #731 no region ring from an earlier battle
    region_blobs_.clear();
    tint_surface_.clear();  // #731
    pulse_activation_seen_ = 0;   // mcx4 t15
    win_banner_.clear();
    targeting_.reset();  // no pick (drop point, ability, beacon, bombing run, bombardment, special weapon) from an earlier battle
    sell_object_ = 0;     // #477: no sell button open from an earlier battle (ids repeat across replays)
    palette_unit_ = 0;    // #296: nor an ability palette
    fly_texts_.clear();   // #664: nor a bounty text (a load's frames can fall inside an old record's 60)
    tsw_pressed_ = false;        // #718 the Death Star switch's latch (the battle reset 0x2f8ff0 clears HUD +0x2040)
    autofire_seen_.clear();  // the default autofire is sent for this battle's objects
    reinforce_blob_.reset();  // nor a drop preview; tether and interface keys reset per battle [port]
    tether_id_ = 0;
    follow_ids_.clear();
    space_focus_latch_.reset();
    focus_selection_requested_ = false;
    win_.set_cursor_locked(false);
    ui_.tactical_hud.close_reinforce_list();  // #463: each battle starts with the reinforcement list closed
    // L1/S4 wave 1: the battle's tactical plots (loaded by CampaignBattles at the tactical push) for STORY_MISSION_LOST;
    // battle-screen story notifications go to that plot set (story_ui_step / battle_input).
    const sim::StorySession* story = session_->host().story();
    battle_plots_ = story ? story->tactical_plots_file() : std::string();
    if (demo_session()) {  // OI host: no load screen; the world is drawn under the main menu from the first frame
        start_battle_view();
        // The skirmish map loader hands every battle the session's map (game_session.cpp): name that one, not the
        // conflict request's label (the skirmish galaxy planet's own map, _Space_Planet_Kuat_01.ted - never loaded).
        std::printf("battle %" PRIu64 ": attract demo, %s map %s at tick %" PRIu64 "\n", battles_seen_, bview_.space() ? "space" : "land",
                    session_->spec().skirmish_map.c_str(), session_->host().frame());
        return;
    }
    const sim::TacticalMode* tm = session_->host().modes().top_tactical();
    const bool space = tm && tm->kind() == objects::ModeKind::Space;
    const PlanetIndex planet = b ? b->request().info.planet : kInvalidPlanet;
    battle_place_ = battle_place_name(planet);
    // ui5 t10: the Mission load dialogs only for a SET_TACTICAL_MAP override or a save taken during the battle
    // (ui::mission_load_screen).
    const bool story_mission = b && ui::mission_load_screen(b->request().story_map, from_save, b->request().map);
    // story t13 / #998 (BT §2.9.1 P10 / P11, story_ui.hpp battle_start_overlay): a story-linked battle opens with the
    // record's presentation (CampaignBattles::linked_presentation) - a new start and a reload of the [AutoSave] (written
    // when the battle began, below); any other battle, or another save's load, with nothing from it.
    {
        const sim::CampaignBattles* cb = session_->battles();
        const bool linked = b && cb && b->request().linked;
        const sim::CampaignBattles::LinkedPresentation none;
        const sim::CampaignBattles::LinkedPresentation& lp = linked ? cb->linked_presentation() : none;
        const bool autosave = from_save && !saves_dir_.empty() && loaded_save_ == save_path(saves_dir_, kAutoSaveName);
        const BattleStartKind kind = !from_save ? BattleStartKind::New : autosave ? BattleStartKind::AutoSaveLoad : BattleStartKind::SaveLoad;
        const BattleStartOverlay start = battle_start_overlay(linked, lp.presentation_a, lp.presentation_b, kind);
        linked_ui_.begin(start.input_block, b ? b->frame() : 0);
        story_start_pending_ = start;
        story_start_battle_ = battles_seen_;
        if (linked)
            std::printf("battle %" PRIu64 ": story link, fade %s, letterbox %s, input block %s\n", battles_seen_, start.fade ? "on" : "off",
                        start.letterbox ? "on" : "off", start.input_block ? "on" : "off");
    }
    // retail writes [AutoSave] at the start of every new load that is not a save load, before the mode starts
    // (campaign and skirmish; not multiplayer): here the battle that was just begun, so Retry restarts the mission. A
    // battle save's load keeps the existing one (#913).
    if (session_ && autosave_at_battle_begin(from_save, demo_session(), !saves_dir_.empty()) && session_->check_save().empty()) {
        std::string err;
        if (!save_game(*session_, saves_dir_, kAutoSaveName, session_title(), unix_now(), nullptr, &err))
            std::fprintf(stderr, "autosave: %s\n", err.c_str());
        else ui_.front.refresh_saves();
    }
    // the dialog first, the blocking BattleView::start only after it has been presented (a Fight answer or a
    // skirmish start opened it even earlier, before the tactical push's own load).
    if (ui_.load.is_open()) load_intro_frames_ = 1;
    else if (!open_battle_load(planet, space, story_mission)) ctl_.notes.push_back("load screen dialog missing");
    if (ui_.load.is_open()) {
        flow_.on(ScreenEvent::BattleLoading);
        battle_view_pending_ = true;
    } else {
        start_battle_view();
        flow_.on(ScreenEvent::BattleShown);
        audio_.music(MusicScene::Battle, local_faction(), space, battle_terrain());
    }
    std::printf("battle %" PRIu64 ": %s map %s at tick %" PRIu64 "\n", battles_seen_, space ? "space" : "land",
                b ? b->request().map.c_str() : "-", session_->host().frame());
}

void App::start_battle_view() {
    battle_view_pending_ = false;
    std::string err;
    bview_.set_blocking_models(!script_.empty() || bench_fixed());  // BM2a: fixed frames draw every model on its first frame  // scripted runs: a new model draws on its first frame (screenshots)
    if (!bview_.start(gpu_, data_, *session_, targets_.width, targets_.height, &err)) {
        std::fprintf(stderr, "battle view: %s\n", err.c_str());
        ctl_.notes.push_back("battle view failed: " + err);
        if (ui_.load.is_open()) ui_.load.close();  // its progress would never fill
        if (flow_.on(ScreenEvent::LoadScreenDone)) {
            audio_.music(MusicScene::Battle, local_faction(), bview_.space(), battle_terrain());
        }
    }
    gpu_.renderer.reset_taa_history();  // a new map: nothing to reproject from
    bview_.camera().set_fov_override(tactical_fov_set_ ? camera_.tactical_fov_deg : 0.0f);  // options: tactical FOV (0 = the data's)
    bview_.camera().set_tuning(option_tuning(bview_.camera().tuning()));  // legacy docs/re/P1_CAMERA_INPUT.md §3.1 options
    battle_simplified_.reset();  // #1537: push campaign faction / simplified colours before the first battle capture
    sync_simplified_colors();
    bview_.capture(*session_);
    {  // the battle players' faction names (hyperspace arrival / exit lines)
        std::vector<std::string> factions;
        if (const galactic::GalacticSim* g = galaxy())
            for (const auto& pl : g->players())
                factions.push_back(pl.faction < g->rules().factions.size() ? g->rules().factions[pl.faction].name : std::string());
        audio_.set_player_factions(std::move(factions));
    }
    audio_.battle_reset();
    cinematic_reset();  // refixf t05
    radar_fog_uploads_ = ~uint64_t{0};
    radar_events_.clear();
    radar_feed_.reset();
    radar_fields_.clear();
    radar_fields_built_ = radar_fields_dirty_ = false;
    radar_terrain_.clear();  // map1 t02
    radar_terrain_built_ = false;
    build_radar_terrain();  // #69 t04: at the battle's start, from the grid as the setup (or the save) left it
}

void App::end_battle() {
    if (session_ && session_->battles())
        for (const std::string& l : session_->battles()->log()) std::printf("  %s\n", l.c_str());
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (session_ && session_->battles() && !session_->battles()->ai_log().empty())
        std::printf("  tactical AI: %s\n", session_->battles()->ai_log().back().c_str());
#endif
    const BattleViewStats& bs = bview_.stats();
    std::printf("battle view: %u objects (%u drawn, %u fog-hidden), %u effects, %u corpse draws, %" PRIu64 " particles spawned, fog %s, %" PRIu64
                " scorch decals, %" PRIu64 " muzzle flashes shown\n",
                bs.objects, bs.drawn, bs.fog_hidden, bs.effects, bs.corpses, bs.particles_spawned, bs.fog_drawn ? "drawn" : (bs.fog ? "present" : "none"),
                bs.decals, bs.muzzles);
#ifdef ALAMO_SIM_HAVE_ANIM
    if (session_ && session_->animation()) {
        const sim::SimAnimStats& as = session_->animation()->stats();
        std::printf("animation: %u models (%u with clips), %u rows created, %u muzzle flashes, %u flinches, %u death clips\n", as.models,
                    as.models_with_clips, as.created, as.muzzle_flashes, as.flinches, as.death_clips);
    }
#endif
    cinematic_reset();  // a shot still running when the battle ends (the hold is released before frame 765)
    linked_ui_.reset();  // story t13
    story_start_pending_.reset();  // #998: a battle that ended before its screen came up
    bview_.stop(gpu_);
    if (ui_.load.is_open()) ui_.load.close();
    orders_.set_selection({});
    hud_feed_.clear();
    hud_battle_view_.reset();
    if (demo_session()) return;  // OI host: no battle-end screen; the attract controller moves on (screen() stays Menu)
    // story t13 (BT §2.9.6): the battle end took the dialog-skip flag 0x140b305ed of a LINK_TACTICAL record: the dialog
    // callback 0x87770 returns without the battle-summary dialog. [M] It also sets the galactic mode's battle-end-closed flag
    // (+0x188, legacy docs/re/STORY.md §4.1 step 6): GENERIC battle_end_closed now, as a closed screen would raise it.
    const sim::CampaignBattles* cb = session_ ? session_->battles() : nullptr;
    if (cb && cb->linked_presentation().last_battle_skipped_dialog && session_->spec().kind != SessionKind::Skirmish) {
        show_battle_end(false);
        story_ui_.generic("battle_end_closed");
        ++linked_dialog_skips_;
        std::printf("battle end: story link, no battle-summary dialog\n");
        flow_.on(ScreenEvent::BattleOver);
        gview_.capture(session_->host());
        audio_.music(MusicScene::Galactic, local_faction());
        return;
    }
    show_battle_end();  // IDD_BATTLE_END_DIALOG; ticks wait for Continue (presentation-only hold)
    if (session_ && session_->spec().kind == SessionKind::Skirmish) {
        flow_.on(ScreenEvent::MainMenu);  // the battle-end screen's Continue goes back to the main menu
        ui_.front.set_in_game(false);
        if (!battle_end_open_) {
            skirmish_ended_ = true;
            if (opt_.smoke.empty()) session_.reset();
            open_main_menu();
        }
        return;
    }
    flow_.on(ScreenEvent::BattleOver);
    gview_.capture(session_->host());
    audio_.music(MusicScene::Galactic, local_faction());
}

// --- P4 host: FoC galactic special systems (legacy docs/re/P4_SIM_SYSTEMS.md) on the presentation side ---

}  // namespace alamo_game_app
