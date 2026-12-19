// alamo_game App: attract demo, movies, story steps, session / battle flow (split from game_main.cpp).
#include "game_app.hpp"
#include "bench_threaded.hpp"
#include "present_latency.hpp"
#include "alamo/game/live_session_host.hpp"
#include "options_pages.hpp"  // new_game_fleet_groups

#include <cstdio>

#include "alamo/audio/audio_system.hpp"

namespace alamo_game_app {

SaliencyFeatures App::saliency_features(const render::SnapshotObject& o, float size, const SaliencyTargets& targets,
                                        const sim::BattleReadView& view) const {
    return targets.features(o, size, data_.types.get_float(o.type, "AI_Combat_Power"), view.movement_speed(o.id));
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
    const auto request = driver_.open_menu(now_s_, opt_.attract, !script_.empty());
    if (request != AttractController::Request::None && !start_attract_map()) driver_.stop();
}

// Per frame (0x22c50): input (keys, buttons, wheel, mouse motion) refreshes the idle clock and never stops the demo;
// idle past Start_Timeout = the demo's tactical pause (step_sim); the map cycles after its delay once the user idles.
bool App::attract_step(const ui::InputFrame& raw) {
    if (!script_.empty() || bench_active()) return false;  // BM2a: no attract demo
    const bool input = raw.keys_pressed != ui::KeySet{} || raw.buttons_pressed != 0 || raw.wheel != 0.0f;
    using D = AttractController::Dialogs;
    const D dialogs = !driver_.attract.armed() ? D::None : ui_.gui.find("IDD_MAIN_MENU_DIALOG") ? D::MainMenu : ui_.gui.top() ? D::Other : D::None;
    const bool finished = screen() == Screen::Menu && demo_session() && session_->skirmish_over();
    if (driver_.step(now_s_, raw.mouse_x, raw.mouse_y, input, dialogs, finished) == AttractController::Request::None) return false;
    if (start_attract_map()) return true;
    stop_attract();
    return false;
}

// The demo session (0x22f10): a land or space battle with no human - the players of faction indices 0 and 6 (FoC: Rebel /
// BasicRebel and Underworld / AI_Player_Underworld; GameSession picks them) - on the controller's map. EaW .rec entries (Gabriel 2026-10-28): the recording is not replayed;
// its header names the map ([port] scan, attract_rec_map) and the same live demo runs there; no map path -> the entry is
// skipped with a warning. [port] fallback: the first space skirmish map when the configured demo cannot start.
bool App::start_attract_map() {
    SessionChoice c;  // make_session_spec's Attract kind (seed + start count, frames past the cycle, no end hold)
    c.kind = GameKind::Attract;
    c.attract_start = driver_.attract.starts();
    c.attract_cycle_seconds = driver_.attract.cycle_delay();
    // no slot factions - the demo's sides are faction indices (GameSession, 0x22f10); empty slots take the data's
    // default_skirmish_faction for the scaffolding galaxy.
    std::vector<std::string> maps;
    std::string entry = driver_.attract.map();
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
            ++driver_.attract_runs;
            driver_.demo.restart();
            audio_flags();
            std::printf("attract: demo on %s (start %" PRIu64 ")\n", m.c_str(), driver_.attract.starts());
            return true;
        }
    }
    return false;
}

// 0x22bf0: the demo game ends; the dialogs, the menu music and screen() are the caller's.
void App::stop_attract() {
    driver_.stop();
    if (demo_session()) end_session();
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
        if (!cine().cam.active()) {
            cine().cam.toggle(battle_cam_gates(), battle_cam_picks());
            battle_cam_sync();
        }
        if (cine().cam.active()) return;
    }
    const sim::LiveBattleReadView rv(*b);  // #811
    const std::vector<render::SnapshotObject>& objs = bview_.frame().objects;
    const render::SnapshotObject* target = nullptr;
    DemoCamera& demo = driver_.demo;
    const DemoCameraTuning tune;
    for (const render::SnapshotObject& o : objs)
        if (o.id == demo.target && rv.has_combat_unit(o.id)) target = &o;
    if (!target || demo.shot_start < 0.0 || now_s_ - demo.shot_start > tune.shot_seconds) {
        std::vector<const render::SnapshotObject*> units;
        // [M] only hulls that are drawn (model, not fogged / contained / dying) and fly (no stations).
        constexpr uint8_t kNotShown = render::kSnapDying | render::kSnapBackground | render::kSnapFogHidden | render::kSnapCorpse | render::kSnapContained;
        for (const render::SnapshotObject& o : objs) {
            if (o.owner < 0 || !rv.has_combat_unit(o.id) || (o.flags & render::kSnapDrawable) == 0 || (o.flags & kNotShown) != 0) continue;
            if (const auto movement = rv.movement(o.id); movement && movement->max_speed > 0.0f) units.push_back(&o);
        }
        if (units.empty())
            for (const render::SnapshotObject& o : objs)
                if (o.owner >= 0 && rv.has_combat_unit(o.id)) units.push_back(&o);
        if (units.empty()) return;
        // mcx4 (MCX4_T11_T12_RE_ANSWERS §C2): the interesting object by the Saliency_* score. [port] the shown target is
        // left out while another candidate exists (variety between shots); size = the squared target radius, power =
        // the type's AI_Combat_Power, speed = the current speed (per-tick distance).
        SaliencyTargets targets(SaliencyTargets::SelfTargets::Exclude);
        const auto cands = targets.demo_candidates(units, [&](int32_t id) { return rv.current_target(id); }, demo.target);
        std::vector<game::SaliencyFeatures> feats;
        for (const render::SnapshotObject* u : cands) {
            const float r = rv.target_radius(u->id);
            feats.push_back(saliency_features(*u, r * r, targets, rv));
        }
        const size_t pick = game::saliency_pick(feats, driver_.saliency);
        target = pick < cands.size() ? cands[pick] : units[demo.shots % units.size()];
        ++demo.shots;
        demo.target = target->id;
        demo.shot_start = now_s_;
        demo.stats.run = 0;
        if (demo.side_view) demo.yaw = demo_side_yaw_deg(target->facing.x, target->facing.y, bview_.camera().yaw_deg());  // a cut
    }
    ui::TacticalCameraController& cam = bview_.camera();
    cam.jump_to({target->position.x, target->position.y, target->position.z});
    if (demo.side_view) {
        demo.yaw = demo_shot_yaw_deg(demo.yaw, target->facing.x, target->facing.y, static_cast<float>(now_s_ - demo.shot_start), dt_, tune);
        cam.set_yaw_deg(demo.yaw);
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
    ++demo.stats.frames;
    if (demo_view_alignment(yaw_now, target->facing.x, target->facing.y) > 0.866f) {
        ++demo.stats.target_nose_on;
        demo.stats.longest_run = std::max(demo.stats.longest_run, ++demo.stats.run);
    } else {
        demo.stats.run = 0;
    }
    for (const render::SnapshotObject& o : objs) {
        if (o.owner < 0 || !rv.has_combat_unit(o.id)) continue;
        const float dx = o.position.x - cp.target.x, dy = o.position.y - cp.target.y;
        if (dx * dx + dy * dy > cam.distance() * cam.distance()) continue;  // roughly what is on screen
        ++demo.stats.hulls;
        if (demo_view_alignment(yaw_now, o.facing.x, o.facing.y) > 0.866f) ++demo.stats.hulls_nose_on;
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
    audio_.set_flags(ui_.gui.has_focus(), driver_.attract.running());
    // #50 t08 gate 5: a tutorial player (story reward TUTORIAL_PLAYER) hears no HUD VO in a battle.
    bool tutorial = false;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    if (screen() == Screen::Battle && bview_.active()) {
        if (const auto pub = bview_.latest_publication()) {
            if (const auto hc = published_hud_copy(*pub); hc && hc->has_full_data()) {
                audio_.set_tutorial_player(hc->meta().tutorial_player);
                return;
            }
        }
    }
#endif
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
    if (!session_ && game::live_session_host_ptr(session_ui_.live_sim)) {  // #2036: the owner's copies (LiveStoryBatch)
        std::vector<std::string>& owner_msgs = session_ui_.live_story.batch.lua_messages;
        for (const std::string& m : owner_msgs) std::fprintf(stderr, "[story lua] %s\n", m.c_str());
        owner_msgs.clear();
        return;
    }
    const sim::StorySession* story = session_ ? session_->host().story() : nullptr;
    if (!story) {
        (void)session_ui_.playback.first_message(0);
        return;
    }
    const std::vector<std::string>& msgs = story->lua_messages();
    for (size_t i = session_ui_.playback.first_message(msgs.size()); i < msgs.size(); ++i)
        std::fprintf(stderr, "[story lua] %s\n", msgs[i].c_str());
#endif
}

// The Lua presentation's camera is cinematic (listener at the camera, legacy docs/re/AUDIO.md §1.2).
bool App::presentation_cinematic() const {
#ifdef ALAMO_GAME_HAVE_CONTROLS
    if (screen() == Screen::Battle && bview_.active()) {
        if (const auto pub = bview_.latest_publication()) {
            if (const auto hc = published_hud_copy(*pub); hc && hc->has_full_data())
                return hc->meta().presentation_cinematic;
        }
    }
#endif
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
    while (menu_.movie_index < opt_.movies.size()) {
        const std::string& name = opt_.movies[menu_.movie_index++];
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
    const bool skip = !full_movie_.cannot_skip() && (controls_.world.key_pressed(ui::vk::kEscape) || controls_.world.key_pressed(ui::vk::kSpace));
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
void App::galactic_lua_particles(std::span<const lua::ParticleEffectRequest> fx, bool galactic) {
    if (fx.empty()) return;
    if (galactic && gview_.frame().planets.empty()) return;  // the map is not built yet: keep the requests
    for (const lua::ParticleEffectRequest& r : fx) {
        if (!session_ui_.playback.next_effect(r.seq)) continue;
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
        (void)gview_.spawn_planet_particle(r.type_name, static_cast<uint32_t>(r.object), bones, life, now_s_, true);
    }
}

void App::galactic_lua_particles(const lua::PresentationLog& log) {
    const galactic::GalacticSim* g = session_ ? session_->galaxy() : nullptr;
    const bool galactic = g && !session_->battle() && screen() == Screen::Galactic;
    galactic_lua_particles(std::span<const lua::ParticleEffectRequest>(log.particle_effects()), galactic);
}
#endif

void App::drain_live_story(game::LiveSessionHost& live) {
    session_ui_.live_story.state = live.story_state();
    session_ui_.live_story.pending.apply(session_ui_.live_story.state);  // #2061
    session_ui_.live_story.batch.append(live.drain_story_batch());
}

// Lua presentation ops of the story VMs (lua::PresentationLog, read between ticks): Play_Bink_Movie -> the full-screen
// slot, or the HUD advisor slot for *_LOOP* movies [port]; Stop_Bink_Movie stops both; the audio ops go to GameAudio
// (apply_presentation_audio). The script's movie block finishes on sim frames (movie_frames), not on playback.
void App::lua_presentation() {
#ifdef ALAMO_SIM_HAVE_STORY
    auto make_events = [this](const lua::PresentationLog* log) {
        game::StoryOverlay::Events events;
        events.log = log;
        events.cinematic = [this](const auto& e) { script_cinematic_event(e); };
        events.movie = [this](const auto& e) {
            const std::string& name = e.args.front().text;
            const std::string up = ascii_upper(name);
            std::string err;
            const bool loop = up.find("_LOOP") != std::string::npos;
            const bool opened = loop ? open_advisor_movie(name, true, &err) : full_movie_.open(data_, audio_, name, false, &err);
            if (!opened) std::fprintf(stderr, "Lua movie %s: %s\n", name.c_str(), err.c_str());
        };
        events.stop_movies = [this] { stop_movies(); };
        events.message = [this](const auto& e) { story_present_lua(e); };
        events.retry = [this] { if (info_ui_.screens.show_retry()) ++totals_.retry_boxes; };
        return events;
    };

    auto apply_gui_events = [this](std::span<const lua::PresentationEvent> evs) {
#ifdef ALAMO_UI_HAVE_LUA
        std::vector<ui::GuiScriptCall> calls;
        ui::gui_script_calls(evs, calls);
        if (calls.empty()) return;
        ui::HudButtons& buttons = screen() == Screen::Battle ? ui_.tactical_hud.buttons() : ui_.galactic_hud.buttons();
        std::vector<std::string> errs;
        totals_.gui_calls_applied +=
            ui::apply_gui_scripts(std::span<const ui::GuiScriptCall>(calls), ui_.components, buttons, &ui_.text, now_s_, &errs);
        for (const std::string& er : errs) std::fprintf(stderr, "Lua GUI: %s\n", er.c_str());
#else
        (void)evs;
#endif
    };

    if (!session_) {
        auto* live = game::live_session_host_ptr(session_ui_.live_sim);
        if (!live) return;
        auto& batch = session_ui_.live_story.batch;
        if (!batch.lua_events.empty()) {
            const game::StoryOverlay::Events events = make_events(nullptr);
            const auto scene = story_scene();
            for (const auto& e : batch.lua_events) story_.dispatch(session_ui_.playback, e, scene, events);
            audio_.apply_presentation(batch.lua_events, &session_ui_.playback.audio_cursor());
            apply_gui_events(batch.lua_events);
            batch.lua_events.clear();
        }
        if (!batch.particle_effects.empty()) {
            const bool galactic = !live->in_battle() && screen() == Screen::Galactic;
            if (!galactic || !gview_.frame().planets.empty()) {
                galactic_lua_particles(std::span<const lua::ParticleEffectRequest>(batch.particle_effects), galactic);
                batch.particle_effects.clear();
            }
        }
        return;
    }

    sim::StorySession* story = session_ ? session_->host().story() : nullptr;
    lua::PresentationLog* log = story ? story->presentation() : nullptr;
    if (!log) return;
    script_cinematic_frame();  // a new battle forgets the last one's cinematic state
    const game::StoryOverlay::Events events = make_events(log);
    const auto scene = story_scene();
    for (const auto& e : log->events()) story_.dispatch(session_ui_.playback, e, scene, events);
    audio_.apply_presentation(log->events(), &session_ui_.playback.audio_cursor());
    galactic_lua_particles(*log);
    {  // Cinematic_Hyperspace_In arrival sounds due this frame (0x5c9a80 timer 45: delay + 20 frames after the call)
        const auto b = sim::live_battle_view(battle());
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
    if (session_ui_.playback.gui_changed(log->events().size())) {
        std::vector<ui::GuiScriptCall> calls;
        ui::gui_script_calls(*log, calls);
        if (const size_t first = session_ui_.playback.first_gui_call(calls.size()); calls.size() > first) {
            ui::HudButtons& buttons = screen() == Screen::Battle ? ui_.tactical_hud.buttons() : ui_.galactic_hud.buttons();
            std::vector<std::string> errs;
            totals_.gui_calls_applied += ui::apply_gui_scripts(std::span<const ui::GuiScriptCall>(calls).subspan(first), ui_.components,
                                                        buttons, &ui_.text, now_s_, &errs);
            for (const std::string& er : errs) std::fprintf(stderr, "Lua GUI: %s\n", er.c_str());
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
    const auto frame = sim::LiveBattleReadView(*b).frame();
    if (session_ui_.battle.camera.script_restart(b, frame)) session_->script_cinematics().reset();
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
    const auto b = sim::live_battle_view(battle());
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
    std::vector<StoryMediaCue> cues;
    if (!session_) {
        auto* live = game::live_session_host_ptr(session_ui_.live_sim);
        if (!live || demo_session() || !session_ui_.live_story.state.story_running) {
            if (session_ui_.story_present_story) {
                session_ui_.presenter.reset();
                session_ui_.story_present_story = nullptr;
            }
            return;
        }
        if (session_ui_.story_present_story != live) {
            session_ui_.presenter.reset();
            story_present_setup();
            session_ui_.story_present_story = live;
            if (!menu_.saves.loaded_path.empty()) (void)story_present_restore();
        }
        auto& batch = session_ui_.live_story.batch;
        for (const CopiedStoryReward& r : batch.rewards) {
            session_ui_.presenter.on_reward(r.reward_type, r.params, now_s_, r.mode);
            if (!r.lasting && !r.media_cues.empty()) {
                cues.insert(cues.end(), r.media_cues.begin(), r.media_cues.end());
            }
        }
        batch.rewards.clear();
        if (batch.stop_advisor && !advisor_.story_playing()) {
            advisor_movie_.stop(audio_);
            gpu_.hud.clear_image_page(kAdvisorPage);
        }
        batch.stop_advisor = false;
        story_present_frame();
    } else {
        sim::StorySession* story = session_ && !demo_session() ? session_->host().story() : nullptr;
        if (!story) {
            session_ui_.playback.reset_rewards();
            if (session_ui_.story_present_story) {  // the story ended with its session: the presenter's text, locks and pointers go
                session_ui_.presenter.reset();
                session_ui_.story_present_story = nullptr;
            }
            return;
        }
        // modc t45 (STORY_REWARDS_GALACTIC §2.1, retail 0x44a3f0): a LOAD_CAMPAIGN request ends the running game (no end
        // screen) and starts the campaign it names, on the next frame.
        if (std::optional<sim::StoryLoadCampaign> lc = story->take_load_campaign()) {
            load_story_campaign(*lc);
            return;
        }
        auto start = StoryPlayback::Start::Fresh;
        if (session_ui_.story_present_story != story) {
            session_ui_.playback.reset_rewards();
            session_ui_.presenter.reset();
            story_present_setup();
            session_ui_.story_present_story = story;
            const bool loading = !menu_.saves.loaded_path.empty();
            start = StoryPlayback::start(loading, loading && story_present_restore());
        }
        std::vector<StoryPlayback::Plot> plots;
        plots.reserve(story->plot_set_count());
        for (size_t set = 0; set < story->plot_set_count(); ++set)
            plots.push_back({story->model(set).fired(), story_plot_presented(story->plot_set_player(set))});
        const lua::StoryModel* tac = story->tactical_model();
        StoryPlayback::Plot tactical{};
        if (tac) tactical = {tac->fired(), story_plot_presented(story->tactical_player())};
        const auto pending = session_ui_.playback.consume(plots, tactical, tac, totals_.battles, start);
        for (const auto* f : pending.lasting) story_present_reward(*f, 0);

        auto present = [&](const lua::StoryFired& f, uint8_t mode) {
            story_present_reward(f, mode);
            if (!story_reward_media_handles(f.reward_type)) return;
            std::vector<std::string> params;
            for (const auto& p : f.reward_params) params.push_back(p.text);
            story_reward_media(f.reward_type, params, cues);
        };
        for (const auto* f : pending.galactic) present(*f, 0);
        if (pending.stop_advisor && !advisor_.story_playing()) {
            advisor_movie_.stop(audio_);
            gpu_.hud.clear_image_page(kAdvisorPage);
        }
        for (const auto& f : pending.tactical) present(f, bview_.space() ? 1 : 2);
        story_present_frame();
    }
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
                ++totals_.reward_speeches;
            } else if (is_sfx) {
                audio_.ui(c.name);
                ++totals_.reward_speeches;
            }
            continue;
        }
        if (c.kind == StoryMediaCue::Kind::Sfx) {  // the SFX reward (STORY_REWARDS_GALACTIC §1.22), 2D
            audio_.ui(c.name);
            continue;
        }
        if (c.kind == StoryMediaCue::Kind::AdvisorMovie || c.kind == StoryMediaCue::Kind::AdvisorStop) {
            if (advisor_.story_playing()) continue;  // a random-plot offer's dialog holds the slot
            std::string err;
            if (c.kind == StoryMediaCue::Kind::AdvisorMovie) session_ui_.presenter.clear_shown_hint(c.name);  // 6.2: the hint text goes first
            advisor_.light_loop = false;  // the cue owns the advisor slot now (a COMMANDBAR_MOVIE "Light_Loop" included)
            if (c.kind == StoryMediaCue::Kind::AdvisorStop) advisor_movie_.stop(audio_);
            else if (!open_advisor_movie(c.name, c.loop, &err)) std::fprintf(stderr, "advisor movie %s: %s\n", c.name.c_str(), err.c_str());
            if (!advisor_movie_.playing()) gpu_.hud.clear_image_page(kAdvisorPage);
            continue;
        }
        // DISABLE_MOVIES skips START_MOVIE (5.17), and so does PlayModeSwitchMovies No (#725, 0x28bc10 [H]); MOVIE_DONE is
        // raised at once [port].
        // ledger: consumes GameConstants.PlayModeSwitchMovies
        if (!start_movie_plays(session_ui_.presenter.movies_disabled(), data_.db.constants().get_bool("PlayModeSwitchMovies", true))) {
            session_ui_.story_ui.movie_done(c.name);
            continue;
        }
        ++totals_.reward_movies;
        std::string err;
        if (full_movie_.playing()) {  // [inferred] one full-screen movie at a time: the playing one ends first
            session_ui_.story_ui.movie_done(full_movie_.name());
            full_movie_.stop(audio_);
        }
        if (!full_movie_.open(data_, audio_, c.name, false, &err)) {
            std::fprintf(stderr, "story movie %s: %s\n", c.name.c_str(), err.c_str());
            session_ui_.story_ui.movie_done(c.name);
        }
    }
#endif
}

bool App::tactical_story() const {
#ifdef ALAMO_SIM_HAVE_STORY
    if (!session_) {
        const auto* live = game::live_session_host_ptr(session_ui_.live_sim);
        return live && live->in_battle() && session_ui_.live_story.state.has_tactical_story;
    }
    if (!session_ || !session_->battle()) return false;
    const sim::StorySession* story = session_->host().story();
    return story && story->tactical_model() != nullptr;
#else
    return false;
#endif
}

void App::story_ui_step() {
    session_ui_.story_ui.set_battle(tactical_story());
    for (const std::string& e : audio_.take_speech_done()) {
        session_ui_.story_ui.speech_done(e);  // STORY_SPEECH_DONE
        intro_movie_speech_done(e);
    }
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if ((!session_ && !live) || demo_session()) {
        (void)session_ui_.story_ui.take();
        return;
    }
    // retail raises "click" first thing on every left or right press in the HUD handler (there is no "right_click")
    if (controls_.world.button(ui::Button::Left).pressed || controls_.world.button(ui::Button::Right).pressed) session_ui_.story_ui.generic("click");
    // 0x3a310 raises drag_select after a box selection that caught at least one object
    if (screen() == Screen::Battle && controls_.world.button(ui::Button::Left).drag_ended && !session_ui_.orders.selection().empty()) session_ui_.story_ui.generic("drag_select");
    if (screen() == Screen::Battle && session_ui_.story_ui.battle()) session_ui_.story_ui.observe_battle(session_ui_.orders.selection());  // battle-store ids
    if (screen() == Screen::Galactic) {
        StoryUiView v;
        if (session_) {
            const galactic::GalacticSim* g = session_->galaxy();
            for (const uint32_t id : session_ui_.orders.selection()) {
                v.selection.push_back(id);
                if (!g) continue;
                const objects::ObjectHandle h = g->store().find(static_cast<objects::ObjectId>(id));
                if (g->store().alive(h) && g->fleet_of(h) != galactic::kNoFleet)
                    for (const objects::ObjectHandle m : g->contents_of(h)) v.selection.push_back(static_cast<uint32_t>(g->store().id(m)));
            }
            if (const SpecialDialog* d = session_->special_dialog(); d && d->kind == galactic::kSpecialCorruption && session_ui_.panels.corruption.open())
                v.corruption_planet = d->planet_id;
            if (const SpecialDialog* d = session_->special_dialog()) v.special_kind = d->kind;
        } else if (const auto panels = galactic_panels()) {
            for (const uint32_t id : session_ui_.orders.selection()) {
                v.selection.push_back(id);
                if (const auto* fl = panels->fleets.find_fleet(id))
                    for (const auto& m : fl->members) v.selection.push_back(m.id);
            }
            const auto& sd = panels->actions.special_dialog;
            if (sd.open && sd.kind == galactic::kSpecialCorruption && session_ui_.panels.corruption.open())
                v.corruption_planet = sd.planet_id;
            if (sd.open) v.special_kind = sd.kind;
        }
        v.planet = session_ui_.selected_planet;
        v.zoomed = gview_.camera().zoomed();
        v.zoom_planet = session_ui_.zoom_planet;
        if (const ui::GalacticDrag& drag = ui_.galactic_hud.drag(); drag.active) v.drag = drag.fleet_index == -1 ? 2 : 1;
        session_ui_.story_ui.observe(v);
    }
    bool sent_dedicated = false;
    for (const sim::StoryUiNotification& n : session_ui_.story_ui.take()) {
        if (bench_active()) {
            driver_.bench.story_pending.push_back(n);  // BM2a: sent before the next tick (bench_step_sim)
        } else if (session_) {
            if (!session_ui_.story_feedback().replay_active() && session_->notify_story_ui(n)) ++totals_.story_ui_sent;
        } else if (live) {
            StoryFeedbackEnvelope env;
            env.session_generation = session_ui_.admission.session_generation;
            env.mode_instance = live->mode_instance();
            if (screen() == Screen::Battle && bview_.active()) env.origin_tick = published_battle_tick();
            else if (const auto snap = gview_.latest_snapshot()) env.origin_tick = snap->tick;
            env.notification = n;
            const StoryFeedbackReceipt rec =
                session_ui_.story_feedback().submit_notification(env, session_ui_.admission.queue());
            if (rec.submitted()) {
                ++totals_.story_ui_sent;
                sent_dedicated = true;
            }
        }
    }
    if (sent_dedicated && live) live->wake_controls();
}

void App::shutdown() {
    set_os_cursor_hidden(false);
    restore_display_mode();  // [port] the monitor mode a video option switched
    stop_movies();
    gpu_.ring.wait_idle();
    ctx_.wait_idle();
    gpu_.timer.shutdown();  // the benchmark's GPU timer (bench_finish normally shuts it down first)
    // #2042: join the dedicated SimOwner before anything its hooks read goes: gview_'s types, the HUD types, the
    // battle audio / notice streams, the media gate and shot_z_adjust ([this]).
    if (auto* live = game::live_session_host_ptr(session_ui_.live_sim)) {
        live->stop_and_join();
        session_ui_.live_sim.reset();
    }
    if (bview_.active()) bview_.stop(gpu_);
    driver_.bench.threaded_replay.reset();
    session_.reset();
    gview_.destroy();
    ui_.shutdown(gpu_);
    targets_.destroy(gpu_.alloc);
    if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency)) {
        plt->stop_and_join();
        std::printf("%s\n", plt->format_summary().c_str());
        if (!opt_.present_latency_out.empty() && !plt->write_csv(opt_.present_latency_out))
            std::fprintf(stderr, "present_latency: cannot write %s\n", opt_.present_latency_out.c_str());
        ui_.bench_rt.present_latency.reset();
    }
    gpu_.shutdown();
    sc_.shutdown();
}

// The battle map's raw environment type (TED map-info mini 06) for audio: TacticalBattle::terrain_type forces Space (7)
// on space maps for music; the map ambience follows the raw type (#224, retail 0x364f00).
std::string_view App::battle_terrain() const {
    if (bview_.active()) return GameAudioHost::terrain_name(bview_.start_info().terrain_env_count);
    const auto b = sim::live_battle_view(session_ ? session_->battle() : nullptr);
    return b ? GameAudioHost::terrain_name(b->map().info.counts[4]) : std::string_view();
}

std::string App::local_faction() const {
    if (bview_.active() && !bview_.start_info().local_faction.empty()) return bview_.start_info().local_faction;
    if (const auto gp = galactic_panels()) {
        if (const auto* me = gp->diplomacy.find_player(gp->local_player)) return me->faction_name;
    }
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
    o.fleet_groups = new_game_fleet_groups(opt_.fleet_groups, menu_.options.camera);  // [port] --fleet-groups or the option (#175)
    return o;
}

bool App::start_session(const SessionSpec& spec) {
    if (opt_.sim_thread == "dedicated" && !bench_active() && !smoke_keeps_inline()) {
        if (spec.kind == SessionKind::Skirmish && !spec.attract && gpu_.render_pool != nullptr) {
            driver_.stop();
            end_session();
            session_ui_.admission.begin_session();
            session_ui_.battle.audio_stream = std::make_unique<OrderedBattleAudioStream>(512);
            session_ui_.battle.audio_cursor.reset();
            session_ui_.battle.notice_stream = std::make_unique<OrderedBattleNoticeStream>(512);
            session_ui_.battle.notice_cursor.reset();
            battle_overlays_.reset(data_);
            const int64_t now = unix_now();
            DedicatedSkirmishConfig dcfg;
            dcfg.data = &data_;
            dcfg.sim_js = js_.get();
            dcfg.spec = spec;
            dcfg.saves_dir = menu_.saves.directory;
            dcfg.session_title = spec.skirmish_map;
            dcfg.playthrough = new_playthrough_id(now);
            dcfg.playthrough_started = now;
            dcfg.autosave_time = now;
            dcfg.fleet_cohesion = menu_.options.camera.fleet_cohesion;
            dcfg.session_generation = session_ui_.admission.session_generation;
            dcfg.show_path_lines = menu_.options.camera.show_path_lines;
            dcfg.story_text = ui_.story_text_lookup();
            dcfg.admission_queue = &session_ui_.admission.queue();
            dcfg.media_gate = &session_ui_.media_gate();
            dcfg.hud_consts = &hud_consts_;
#ifdef ALAMO_GAME_HAVE_CONTROLS
            dcfg.hud_types = ui_.hud_types;
#endif
            dcfg.shot_z_adjust = [this](objects::TypeIndex type) { return shot_z_adjust(type); };
            dcfg.audio_stream = session_ui_.battle.audio_stream.get();
            dcfg.notice_stream = session_ui_.battle.notice_stream.get();
            DedicatedSkirmishRuntime rt;
            std::string err;
            if (start_dedicated_live_skirmish(dcfg, rt, &err)) {
                if (bview_.start_from_info(gpu_, data_, rt.start_info, targets_.width, targets_.height, &err, {},
                                           ui_.hud_types, &hud_consts_)) {
                    if (!bview_.space()) build_radar_terrain();
                    ui_.set_faction(rt.start_info.local_faction, data_.rules.constants.good_side_name,
                                    data_.rules.constants.evil_side_name);
                    std::string_view prefix;
                    if (const uint32_t fi = data_.rules.find_faction(rt.start_info.local_faction);
                        fi < data_.rules.factions.size())
                        prefix = data_.rules.factions[fi].xml_text("Alternate_Icon_Prefix");
                    ui_.atlas.set_alternate_prefix(prefix);
                    audio_.set_player_factions(rt.start_info.player_factions);
                    audio_.music(MusicScene::Battle, local_faction(), bview_.space(), battle_terrain());
                    if (rt.attach_and_begin(bview_, &err)) {
                        ui_.galactic_hud.buttons().reset_script_state();
                        ui_.tactical_hud.buttons().reset_script_state();
                        drain_live_skirmish_into(*rt.host, bview_);
                        session_ui_.live_sim = rt.host;
                        session_ui_.story_feedback().set_active_context(session_ui_.admission.session_generation,
                                                                        rt.host->mode_instance(), false);
                        drain_live_story(*rt.host);
                        dedicated_session_started(nullptr);  // #2070
                        ++totals_.battles;
                        ui_.front.set_in_game(true);
                        flow_.on(ScreenEvent::BattleShown);
                        std::printf("sim_thread: session=dedicated mode=%s map=%s seed=%u\n",
                                    bview_.space() ? "space" : "land", spec.skirmish_map.c_str(), spec.seed);
                        return true;
                    }
                    bview_.stop(gpu_);
                }
                rt.host->stop_and_join();
            }
            std::fprintf(stderr, "sim_thread: dedicated skirmish start failed (%s), falling back to inline\n",
                         err.c_str());
        } else if (spec.kind == SessionKind::Campaign && !spec.attract && gpu_.render_pool != nullptr) {
            driver_.stop();
            end_session();
            session_ui_.admission.begin_session();
            session_ui_.battle.audio_stream = std::make_unique<OrderedBattleAudioStream>(512);
            session_ui_.battle.audio_cursor.reset();
            session_ui_.battle.notice_stream = std::make_unique<OrderedBattleNoticeStream>(512);
            session_ui_.battle.notice_cursor.reset();
            battle_overlays_.reset(data_);
            const int64_t now = unix_now();
            DedicatedCampaignConfig dcfg;
            dcfg.data = &data_;
            dcfg.sim_js = js_.get();
            dcfg.spec = spec;
            dcfg.saves_dir = menu_.saves.directory;
            dcfg.session_title = spec.campaign;
            dcfg.playthrough = new_playthrough_id(now);
            dcfg.playthrough_started = now;
            dcfg.autosave_time = now;
            dcfg.fleet_cohesion = menu_.options.camera.fleet_cohesion;
            dcfg.session_generation = session_ui_.admission.session_generation;
            dcfg.show_path_lines = menu_.options.camera.show_path_lines;
            dcfg.story_text = ui_.story_text_lookup();
            dcfg.admission_queue = &session_ui_.admission.queue();
            dcfg.media_gate = &session_ui_.media_gate();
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
            dcfg.audio_stream = session_ui_.battle.audio_stream.get();
            dcfg.notice_stream = session_ui_.battle.notice_stream.get();
            DedicatedCampaignRuntime rt;
            std::string err;
            if (start_dedicated_live_campaign(dcfg, rt, &err)) {
                gview_.attach_from_info(rt.galactic_start);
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
                ui_.set_faction(rt.galactic_start.local_faction, data_.rules.constants.good_side_name,
                                data_.rules.constants.evil_side_name);
                std::string_view prefix;
                if (const uint32_t fi = data_.rules.find_faction(rt.galactic_start.local_faction);
                    fi < data_.rules.factions.size())
                    prefix = data_.rules.factions[fi].xml_text("Alternate_Icon_Prefix");
                ui_.atlas.set_alternate_prefix(prefix);
                ui_.galactic_hud.buttons().reset_script_state();
                ui_.tactical_hud.buttons().reset_script_state();
                ui_.gui.close_all();
                ui_.gui.set_backdrop({});
                ui_.front.set_in_game(true);
                session_ui_.live_sim = rt.host;
                session_ui_.story_feedback().set_active_context(session_ui_.admission.session_generation,
                                                                rt.host->mode_instance(), false);
                drain_live_story(*rt.host);
                rt.host->begin_run(clock_ns(t0_));  // #2064 the poll times' origin
                flow_.on(ScreenEvent::CampaignStarted);
                audio_.music(MusicScene::Galactic, rt.galactic_start.local_faction);
                // #2036: what inline enter_session does for a new campaign (ui4 t08, the holocron's first chapter, the
                // game speeds and IDC_AUTORESOLVE the start reset).
                audio_.faction_sfx("SFXEvent_GUI_Start_Campaign");
                ++totals_.galactic.announcements;
                session_ui_.summary_auto_open.arm();
                dedicated_session_started(nullptr);  // #2070 the options and resets of inline session_started
                std::printf("sim_thread: session=dedicated mode=campaign campaign=%s seed=%u\n",
                            spec.campaign.c_str(), spec.seed);
                return true;
            }
            std::fprintf(stderr, "sim_thread: dedicated campaign start failed (%s), falling back to inline\n",
                         err.c_str());
        } else {
            const char* reason = spec.attract ? "attract_demo" : "insufficient_cores";
            std::printf("sim_thread: session=inline fallback_reason=%s\n", reason);
        }
    }
    return enter_session(std::make_unique<GameSession>(data_, *js_, spec, ui_.story_text_lookup()), {}, nullptr);
}

// A dedicated owner that left its tick loop (a failure, a cancelled gate) freezes the game with no other sign: say so
// once per host, on the console and on screen, and fail a smoke run.
void App::report_stopped_owner(game::LiveSessionHost& live) {
    std::string why;
    if (!live.take_owner_stop(&why)) return;
    std::fprintf(stderr, "sim_thread: the dedicated simulation stopped: %s\n", why.c_str());
    screen_line(ui::utf8_to_utf32("The simulation stopped: " + why), ui::Rgba8{255, 80, 80, 255});
    if (!script_.empty()) script_.control.smoke_ok = false;
}

// The owner's own time for the newest tick this frame drained (the overlay's logic row; ft_.sim times the drain only).
void App::note_owner_tick_time(const game::LiveSessionHost& live, uint32_t drained) {
    if (drained == 0) return;
    ft_.ticks_ran = static_cast<uint8_t>(std::min<uint32_t>(drained, 255u));
    if (const game::SimOwner* owner = live.owner())
        if (const auto pub = owner->latest_publication(); pub && pub->timing.tick > 0)
            ft_.logic = static_cast<float>(pub->timing.logic_ms);
}

void App::step_dedicated_live_session() {
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if (!live) return;
    report_stopped_owner(*live);
    game::SimGateInput gate = sim_gate_input();  // #2063: inline sim_tick_plan's holds stop the owner's battle ticks too
    gate.session = true;
    live->set_gate_hold(live->in_battle() && game::sim_tick_plan(gate).hold != game::SimHold::None);
    if (!live->campaign_poll()) {
        const uint32_t drained = game::drain_live_skirmish_into(*live, bview_);
        note_owner_tick_time(*live, drained);
        drain_live_story(*live);
        drain_and_reconcile_admission();
        // #2044: the skirmish's battle-end summary first, as inline play; its Continue ends the session (app_screens).
        if (const auto end = live->battle_end(); end && screen() == Screen::Battle) {
            std::printf("sim_thread: dedicated battle ended at frame %" PRIu64 " (victory=%d)\n", end->final_frame,
                        end->victory ? 1 : 0);
            show_battle_end(end->facts, true);
            flow_.on(ScreenEvent::MainMenu);
            ui_.front.set_in_game(false);
            if (!session_ui_.transition.end_open()) {
                session_ui_.transition.skirmish_ended = true;
                end_session();
                open_main_menu();
            }
        }
        return;
    }

    const uint32_t now_ms = static_cast<uint32_t>(ms_since(t0_));
    // #2036: the inline gate's holds too (a Pause_Game_While_Playing movie, the battle zoom, the load intro, probes)
    const bool campaign_active = game::dedicated_campaign_runs(sim_gate_input(), ui_.load.is_open());
    if (campaign_active) live->post_campaign_begin(frames_, now_ms);
    else live->post_campaign_reset(frames_, now_ms);

    poll_dedicated_save();  // #2041
    if (!session_ui_.live_story.batch.galactic_feedback.empty()) {  // #2041: the owner's galactic feedback facts
        const game::GalacticFeedbackBatch fb = std::exchange(session_ui_.live_story.batch.galactic_feedback, {});
        galactic_feedback(fb);
    }
    bool discontinuity = false;
    const uint32_t drained = game::drain_live_campaign_into(*live, gview_, bview_, discontinuity);
    note_owner_tick_time(*live, drained);
    if (drained > 0) {
        prev_tick_ms_ = discontinuity ? now_ms : last_tick_ms_;
        last_tick_ms_ = now_ms;
    }
    if (discontinuity) {
        session_ui_.panels.clear_route();
        session_ui_.orders.set_selection({});
        session_ui_.admission.selection.reset();
    }
    drain_live_story(*live);
    drain_and_reconcile_admission();
    if (screen() == Screen::Galactic) {
        if (const auto snap = gview_.latest_snapshot(); snap && snap->panels) {
            const auto auth = game::galactic_authoritative_selection(*snap->panels, session_ui_.admission.selection.selection());
            if (session_ui_.admission.selection.on_published_tick(snap->tick, auth))
                session_ui_.orders.set_selection(session_ui_.admission.selection.selection());
        }
    }

    // Galaxy -> Battle transition on the SAME SimOwner.
    if (const auto enter = live->take_battle_enter()) {
        const auto si = std::static_pointer_cast<const BattleView::StartInfo>(enter->start_info);
        std::string berr;
        // #2044: each battle starts with its own overlays and stream cursors (the last battle's batches dropped)
        if (session_ui_.battle.audio_stream) session_ui_.battle.audio_stream->clear();
        if (session_ui_.battle.notice_stream) session_ui_.battle.notice_stream->clear();
        session_ui_.battle.audio_cursor.reset();
        session_ui_.battle.notice_cursor.reset();
        battle_overlays_.reset(data_);
        win_.set_cursor_locked(false);
        ui_.tactical_hud.close_reinforce_list();
        if (si && bview_.start_from_info(gpu_, data_, *si, targets_.width, targets_.height, &berr, {}, ui_.hud_types,
                                         &hud_consts_)) {
            if (!bview_.space()) build_radar_terrain();
            audio_.set_player_factions(si->player_factions);
            audio_.music(MusicScene::Battle, local_faction(), bview_.space(), battle_terrain());
            ++totals_.battles;
            if (game::attach_dedicated_campaign_battle(*live, bview_, *si, &berr)) {
                ui_.tactical_hud.buttons().reset_script_state();
                session_ui_.battle_plots = enter->battle_plots;
                session_ui_.story_feedback().set_active_context(session_ui_.admission.session_generation,
                                                                live->mode_instance(), false);
                flow_.on(ScreenEvent::BattleShown);
            } else {
                std::fprintf(stderr, "sim_thread: campaign battle attach failed: %s\n", berr.c_str());
                bview_.stop(gpu_);
                (void)live->resume_after_battle_enter();
            }
        } else {
            std::fprintf(stderr, "sim_thread: campaign battle view start failed: %s\n", berr.c_str());
            (void)live->resume_after_battle_enter();
        }
    }

    // Battle -> Galaxy transition on the SAME SimOwner.
    if (const auto end = live->battle_end(); end && screen() == Screen::Battle) {
        consume_published_battle_streams();
        if (bview_.active()) bview_.stop(gpu_);
        session_ui_.story_feedback().set_active_context(session_ui_.admission.session_generation,
                                                        live->mode_instance(), false);
        // #2044: the inline battle end's summary (losses, bounty, time, efficiency, heroes, tally, STORY_MISSION_LOST, music)
        show_battle_end(end->facts, !end->skipped_dialog);
        flow_.on(ScreenEvent::BattleOver);
        if (end->skipped_dialog) {
            session_ui_.story_ui.generic("battle_end_closed");
            audio_.music(MusicScene::Galactic, local_faction());
            (void)live->resume_galaxy_after_battle_end();
        }
    }

    // Auto-resolve results captured on the owner thread.
    while (const auto ar = live->take_auto_resolve()) {
        if (const auto panels = galactic_panels()) auto_resolve_result(*panels, ar->entry);
    }

    // Campaign end / LOAD_CAMPAIGN captured on the owner thread (#1938 19b.1).
    if (const auto cend = live->campaign_end()) {
#ifdef ALAMO_SIM_HAVE_STORY
        if (cend->load_campaign_pending) {
            sim::StoryLoadCampaign lc;
            lc.name = cend->load_campaign_name;
            lc.side = cend->load_campaign_side;
            lc.difficulty = cend->load_campaign_difficulty;
            load_story_campaign(lc);
            return;
        }
#endif
        if (cend->ended && !session_ui_.campaign_over && end_screen_clear()) {
            show_campaign_end(cend->victory);
        }
    }
}

bool App::enter_session(std::unique_ptr<GameSession> next, std::string path, const commands::CommandRecording* replay) {
    if (next->loaded() || !next->spec().attract) driver_.stop();  // 0x22bf0: a real game ends the demo
    end_session();
    session_ = std::move(next);
    session_ui_.admission.begin_session();
    const SessionSpec& spec = session_->spec();
    // #1908: Lua Add_Dialog_Text lines read the pinned immutable text snapshot (no App / UI capture); a missing id
    // shows as itself (0x140a7bc58).
    std::vector<std::string> diag;
    if (!enter_game_session(*session_, recording_, replay, ui_.story_text_lookup(), diag)) {
        for (const std::string& d : diag) std::fprintf(stderr, "session: %s\n", d.c_str());
        session_.reset();
        return false;
    }
    const uint64_t mode = session_->active_mode_instance();
    session_ui_.story_feedback().set_active_context(session_ui_.admission.session_generation, mode,
                                                    replay != nullptr || session_->replay_active());
    session_ui_.media_gate().retire_mode(session_ui_.admission.session_generation, mode);
    menu_.saves.entered(std::move(path), session_->loaded());
    if (session_->loaded()) {
        menu_.paused = false;
    } else if (!spec.attract) {
        // #157: a loaded save keeps its battle's fleet cohesion.
        if (menu_.options.camera.fleet_cohesion) session_->set_fleet_cohesion(true);
        std::printf("session: seed %u (replay with --seed %u)\n", spec.seed, spec.seed);
    }
    session_started(diag);
    if (session_->loaded()) {
        controls_.hotkeys.set_paused(session_->pause_requested());
        return true;
    }
    // ui4 t08 [port]: a new campaign (not a load, a skirmish or the attract demo) plays the faction's
    // SFXEvent_GUI_Start_Campaign once it has started.
    if (spec.kind == SessionKind::Campaign && !spec.attract && galaxy()) {
        audio_.faction_sfx("SFXEvent_GUI_Start_Campaign");
        ++totals_.galactic.announcements;
        session_ui_.summary_auto_open.arm();  // [port: Gabriel] the mission holocron opens with the first chapter (galactic_screens)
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
    const SessionSpec old = session_ ? session_->spec()
                                     : (live_session_host_ptr(session_ui_.live_sim)
                                            ? live_session_host_ptr(session_ui_.live_sim)->snapshot().spec
                                            : SessionSpec{});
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
    if (!start_session(s)) {
        control().notes.push_back("campaign " + c->name + " (LOAD_CAMPAIGN) did not start");
        open_main_menu();
    }
}
#endif

// The presentation side of a session that just started or was loaded (session_ is set).
void App::session_started(const std::vector<std::string>& diag) {
    const SessionSpec& spec = session_->spec();
    session_->set_presentation_events(true);  // GameAudioHost::on_events in post_tick
    // [port: Gabriel] a new game (or a save from before playthroughs) starts a playthrough its saves are grouped under.
    if (session_->playthrough().empty()) {
        const int64_t now = unix_now();
        session_->set_playthrough(new_playthrough_id(now), now);
    }
    apply_gameplay_options();  // the session start reset the game speed indices (legacy docs/re/MAIN_LOOP.md §1.5)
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
    hologram_reset();  // #331
    // every save carries the presenter (game chunk v2); a story session reads it back in story_reward_step, a
    // loaded game without a story here.
    ui_.galactic_hud.clear_fleet_order();
    session_->set_presentation_writer([this](ByteWriter& w) {
        session_ui_.presenter.write(w, now_s_);
        ui_.galactic_hud.write_fleet_order(w);
    });
    // #1003 (GALACTIC_DIALOGS §5.1.1): the build tab is saved with the game; a loaded game re-applies it silently.
    session_->set_build_tab_source([this] { return ui_.galactic_hud.build_space_tab(); });
    if (session_->loaded()) ui_.galactic_hud.restore_build_tab(session_->loaded_build_tab_space());
    // #1014: the story fade and bars too; a loaded game's come back after the mode check of the screen it returns to
    // (StoryOverlay::begin, which clears them on the load's screen change).
    session_->set_overlay_writer([this](ByteWriter& w) { story_.write(w, now_s_); });
    story_.load(session_->loaded() ? session_->take_loaded_overlay() : std::nullopt,
                session_->in_battle() ? StoryPlayback::Screen::Battle : StoryPlayback::Screen::Galactic);
    if (session_->loaded() && !session_->story_running()) {
        session_ui_.presenter.reset();
        story_present_restore();
    }
    session_ui_.transition.cancel(*this);
    controls_.hotkeys.set_paused(false);  // OI host: a new session starts unpaused (the Pause hotkey's first press pauses)
    if (spec.attract) {  // OI host: the demo runs behind the main menu - the menu, its faction and backdrop stay
        flow_.on(ScreenEvent::MainMenu);
        std::printf("session: attract demo %s\n", spec.skirmish_map.c_str());
        for (const std::string& d : diag) std::printf("  session: %s\n", d.c_str());
        return;
    }
    ui_.galactic_hud.buttons().reset_script_state();  // and no Lua GUI overrides from the last game
    ui_.tactical_hud.buttons().reset_script_state();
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
    capture_galactic_view();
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
        std::printf("  session: loaded from %s at tick %" PRIu64 "%s\n", menu_.saves.loaded_path.c_str(), session_->host().frame(),
                    session_->pause_requested() ? " (paused)" : "");
    for (const std::string& d : diag) std::printf("  session: %s\n", d.c_str());
    // N1: a save taken during a battle comes back in it: the battle opens now (its load screen, then Begin), before any
    // tick - post_tick would only notice the pushed battle after a first tick on the galactic map / hidden skirmish galaxy.
    if (session_->in_battle()) begin_battle(session_->loaded());
}

bool App::open_advisor_movie(std::string_view name, bool loop, std::string* err, MovieSlot::Lookup lookup) {
    session_ui_.battle.intro_movie_line.clear();  // MovieSlot::open stops the previous movie even if opening fails
    return advisor_movie_.open(data_, audio_, name, loop, err, lookup);
}

void App::stop_intro_movie() {
    if (session_ui_.battle.intro_movie_line.empty()) return;
    session_ui_.battle.intro_movie_line.clear();
    if (advisor_.story_playing() || !advisor_movie_.playing()) return;
    advisor_movie_.stop(audio_);
    gpu_.hud.clear_image_page(kAdvisorPage);
}

void App::end_session() {
    if (auto* live = live_session_host_ptr(session_ui_.live_sim)) {
        live->stop_and_join();
        session_ui_.live_sim.reset();
    }
    session_ui_.live_story.pending.reset();  // #2061: requests of the session that ended
    stop_intro_movie();
    if (bview_.active()) bview_.stop(gpu_);
    cinematic_reset();  // #564: the battle cam, its engine loop and the TSW shot end with the session
    if (ui_.load.is_open()) ui_.load.close();
    session_ui_.transition.cancel(*this);
    hologram_reset();  // #331 its talking head ends with the session
    if (light_loop_held()) {  // the HUD's Light_Loop ends with the session (light_loop_step no longer runs)
        advisor_movie_.stop(audio_);
        gpu_.hud.clear_image_page(kAdvisorPage);
    }
    advisor_.light_loop = false;
    if (session_ui_.campaign_over) {  // #725: the campaign-end movie chain (the looping Credits) ends with the session
        full_movie_.stop(audio_);
        gpu_.hud.clear_image_page(kMoviePage);
    }
    story_.cancel_load();  // #1014: a loaded game's fade / bars not yet restored go with it
    if (menu_.saves.async_ops) menu_.saves.async_ops->cancel_all();
    session_.reset();
    ui_.galactic_hud.cancel_drag();  // a held press belongs to the outgoing fleet roster
    session_ui_.media_gate().request_cancel();
    session_ui_.end_session();
    ui_.front.set_in_game(false);
}

void App::begin_battle(bool from_save) {
    const auto b = sim::live_battle_view(session_->battle());
    session_ui_.end_battle();
    const uint64_t mode = session_->active_mode_instance();
    session_ui_.story_feedback().set_active_context(session_ui_.admission.session_generation, mode,
                                                    session_->replay_active());
    session_ui_.media_gate().retire_mode(session_ui_.admission.session_generation, mode);
    session_ui_.battle.encyclopedia.panel.init(ui_.components, ui_.atlas, *ui_.fonts, &ui_.text);
    session_ui_.battle.encyclopedia.panel.set_config(info_ui_.config);
    ++totals_.battles;
    if (b) session_ui_.battle.observers.seed_reserves(*b, local_player());
    battle_overlays_.reset(data_);
    win_.set_cursor_locked(false);
    ui_.tactical_hud.close_reinforce_list();  // #463: each battle starts with the reinforcement list closed
    // L1/S4 wave 1: the battle's tactical plots (loaded by CampaignBattles at the tactical push) for STORY_MISSION_LOST;
    // battle-screen story notifications go to that plot set (story_ui_step / battle_input).
    const sim::StorySession* story = session_->host().story();
    session_ui_.battle_plots = story ? story->tactical_plots_file() : std::string();
    if (demo_session()) {  // OI host: no load screen; the world is drawn under the main menu from the first frame
        start_battle_view();
        // The skirmish map loader hands every battle the session's map (game_session.cpp): name that one, not the
        // conflict request's label (the skirmish galaxy planet's own map, _Space_Planet_Kuat_01.ted - never loaded).
        std::printf("battle %" PRIu64 ": attract demo, %s map %s at tick %" PRIu64 "\n", totals_.battles, bview_.space() ? "space" : "land",
                    session_->spec().skirmish_map.c_str(), session_->host().frame());
        return;
    }
    const sim::TacticalMode* tm = session_->host().modes().top_tactical();
    const bool space = tm && tm->kind() == objects::ModeKind::Space;
    const auto* request = b ? b->battle_request() : nullptr;
    const PlanetIndex planet = request ? request->info.planet : kInvalidPlanet;
    session_ui_.transition.place = battle_place(planet).name;
    BattleTransition::Start entry;
    entry.from_save = from_save;
    entry.autosave = from_save && !menu_.saves.directory.empty() && menu_.saves.loaded_path == save_path(menu_.saves.directory, kAutoSaveName);
    if (request) {
        entry.story_map = request->story_map;
        entry.map = request->map;
        if (const auto* cb = session_->battles(); cb && request->linked) {
            entry.linked = true;
            entry.presentation_a = cb->linked_presentation().presentation_a;
            entry.presentation_b = cb->linked_presentation().presentation_b;
        }
    }
    {  // #998 apply the linked overlay only once that battle is visible
        const auto start = session_ui_.transition.story_start(entry, totals_.battles);
        story_.linked().begin(start.input_block, b ? b->frame() : 0);
        if (entry.linked)
            std::printf("battle %" PRIu64 ": story link, fade %s, letterbox %s, input block %s\n", totals_.battles, start.fade ? "on" : "off",
                        start.letterbox ? "on" : "off", start.input_block ? "on" : "off");
    }
    // retail writes [AutoSave] at the start of every new load that is not a save load, before the mode starts
    // (campaign and skirmish; not multiplayer): here the battle that was just begun, so Retry restarts the mission. A
    // battle save's load keeps the existing one (#913).
    if (session_ && autosave_at_battle_begin(from_save, demo_session(), !menu_.saves.directory.empty()) && session_->check_save().empty()) {
        std::string err;
        if (!save_game(*session_, menu_.saves.directory, kAutoSaveName, session_title(), unix_now(), nullptr, &err))
            std::fprintf(stderr, "autosave: %s\n", err.c_str());
        else ui_.front.refresh_saves();
    }
    // the dialog first, the blocking BattleView::start only after it has been presented (a Fight answer or a
    // skirmish start opened it even earlier, before the tactical push's own load).
    if (session_ui_.transition.begin(*this, planet, space, entry, ui_.load.is_open())) {
        flow_.on(ScreenEvent::BattleLoading);
    } else {
        control().notes.push_back("load screen dialog missing");
        flow_.on(ScreenEvent::BattleShown);
        audio_.music(MusicScene::Battle, local_faction(), space, battle_terrain());
    }
    std::printf("battle %" PRIu64 ": %s map %s at tick %" PRIu64 "\n", totals_.battles, space ? "space" : "land",
                request ? request->map.c_str() : "-", session_->host().frame());
}

void App::start_battle_view() {
    std::string err;
    bview_.set_blocking_models(!script_.empty() || bench_fixed());  // BM2a: fixed frames draw every model on its first frame  // scripted runs: a new model draws on its first frame (screenshots)
    session_ui_.battle.audio_stream = std::make_unique<OrderedBattleAudioStream>(512);
    session_ui_.battle.audio_cursor.reset();
    session_ui_.battle.notice_stream = std::make_unique<OrderedBattleNoticeStream>(512);
    session_ui_.battle.notice_cursor.reset();
    if (!bview_.start(gpu_, data_, *session_, targets_.width, targets_.height, &err, ui_.hud_types, &hud_consts_)) {
        std::fprintf(stderr, "battle view: %s\n", err.c_str());
        control().notes.push_back("battle view failed: " + err);
        if (demo_session()) {
            driver_.clear_fades();  // the failed view cannot reach the reveal frame
            return;
        }
        if (ui_.load.is_open()) ui_.load.close();  // its progress would never fill
        if (flow_.on(ScreenEvent::LoadScreenDone)) {
            audio_.music(MusicScene::Battle, local_faction(), bview_.space(), battle_terrain());
        }
    } else if (!demo_session()) {
        // Preload move-ack particles and radar event models during battle load so first right-click / ping never stalls gameplay.
        bview_.preload_move_acks(ui_.tactical_config.ack_fx);
        if (ui_.radar_models_ok) {
            std::vector<ui::HudModelDraw> preload;
            preload.reserve(radar_.settings.events.size());
            for (const auto& [name, ev] : radar_.settings.events) {
                if (ev.model.empty()) continue;
                ui::HudModelDraw d;
                d.model = ev.model;
                preload.push_back(std::move(d));
            }
            std::string merr;
            if (!preload.empty()) {
                (void)ui_.radar_drawer.prepare(gpu_.renderer, preload, &merr);
                ui_.radar_drawer.make_resident(gpu_.renderer);
            }
        }
    }
    gpu_.renderer.reset_taa_history();  // a new map: nothing to reproject from
    bview_.camera().set_fov_override(menu_.options.tactical_fov_set ? menu_.options.camera.tactical_fov_deg : 0.0f);  // options: tactical FOV (0 = the data's)
    bview_.camera().set_tuning(option_tuning(bview_.camera().tuning()));  // legacy docs/re/P1_CAMERA_INPUT.md §3.1 options
    sync_simplified_colors();
    bview_.capture(*session_, bench_live_battle() && !opt_.bench_reduced);
    {  // the battle players' faction names (hyperspace arrival / exit lines)
        std::vector<std::string> factions;
        if (const galactic::GalacticSim* g = galaxy())
            for (const auto& pl : g->players())
                factions.push_back(pl.faction < g->rules().factions.size() ? g->rules().factions[pl.faction].name : std::string());
        audio_.set_player_factions(std::move(factions));
    }
    audio_.battle_reset();
    cinematic_reset();  // refixf t05
    if (!demo_session()) build_radar_terrain();  // #69 t04: snapshot passability before the first simulation tick
}

void App::stop_battle_view() {
    bview_.stop(gpu_);
    if (ui_.load.is_open()) ui_.load.close();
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
    story_.linked().reset();  // story t13
    const auto* cb = session_ ? session_->battles() : nullptr;
    const auto mode = demo_session() ? BattleTransition::Mode::Demo :
                      session_ && session_->spec().kind == SessionKind::Skirmish ? BattleTransition::Mode::Skirmish :
                      BattleTransition::Mode::Campaign;
    const auto end = session_ui_.transition.finish(*this, mode, cb && cb->linked_presentation().last_battle_skipped_dialog);
    session_ui_.orders.set_selection({});
    stop_intro_movie();
    session_ui_.end_battle();
    if (session_) {
        const uint64_t mode_inst = session_->active_mode_instance();
        session_ui_.story_feedback().set_active_context(session_ui_.admission.session_generation, mode_inst,
                                                        session_->replay_active());
        session_ui_.media_gate().retire_mode(session_ui_.admission.session_generation, mode_inst);
    }
    if (end == BattleTransition::End::Demo) return;  // OI host: no battle-end screen; the attract controller moves on (screen() stays Menu)
    // story t13 (BT §2.9.6): the battle end took the dialog-skip flag 0x140b305ed of a LINK_TACTICAL record: the dialog
    // callback 0x87770 returns without the battle-summary dialog. [M] It also sets the galactic mode's battle-end-closed flag
    // (+0x188, legacy docs/re/STORY.md §4.1 step 6): GENERIC battle_end_closed now, as a closed screen would raise it.
    if (end == BattleTransition::End::Skip) {
        show_battle_end(false);
        session_ui_.story_ui.generic("battle_end_closed");
        std::printf("battle end: story link, no battle-summary dialog\n");
        flow_.on(ScreenEvent::BattleOver);
        capture_galactic_view();
        audio_.music(MusicScene::Galactic, local_faction());
        return;
    }
    show_battle_end();  // IDD_BATTLE_END_DIALOG; ticks wait for Continue (presentation-only hold)
    if (end == BattleTransition::End::Skirmish) {
        flow_.on(ScreenEvent::MainMenu);  // the battle-end screen's Continue goes back to the main menu
        ui_.front.set_in_game(false);
        if (!session_ui_.transition.end_open()) {
            session_ui_.transition.skirmish_ended = true;
            if (opt_.smoke.empty()) session_.reset();
            open_main_menu();
        }
        return;
    }
    flow_.on(ScreenEvent::BattleOver);
    capture_galactic_view();
    audio_.music(MusicScene::Galactic, local_faction());
}

// --- P4 host: FoC galactic special systems (legacy docs/re/P4_SIM_SYSTEMS.md) on the presentation side ---

}  // namespace alamo_game_app
