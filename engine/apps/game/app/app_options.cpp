// alamo_game host, the options kept between runs (game_display.hpp OptionsProfile) and the gameplay options the
// sim host applies - alternate mouse controls, the tactical / galactic game speed and the abilities' default autofire.
#include "game_app.hpp"

namespace alamo_game_app {

void App::load_game_options() {
    // Live play only: smoke, replay and benchmark runs keep the defaults (machine and profile independent).
    options_path_ = live_input() && !bench_active() ? default_options_profile_path() : std::string();
    OptionsProfile p;
    p.audio = audio_opts_;
    p.gameplay = gameplay_;
    p.camera = camera_;
    p.tactical_fov_set = tactical_fov_set_;
    if (!load_options_profile(options_path_, p)) return;
    std::printf("options: %s\n", options_path_.c_str());
    audio_opts_ = p.audio;
    gameplay_ = p.gameplay;
    camera_ = p.camera;
    tactical_fov_set_ = p.tactical_fov_set;
    skirmish_profile_ = p.skirmish;
    tutorials_played_ = p.tutorials_played;
    if (!p.keys.empty()) ui_.hotkeys.load(p.keys);
    apply_audio_page();
    apply_camera_page();  // also the key bindings (hotkeys + queue modifier)
    apply_gameplay_options();
}

// the apply hook of each options page (options_pages.hpp), called on the dialog's Accept and after a profile load.
void App::apply_audio_page() { audio_.set_volumes(audio_opts_.master, audio_opts_.sfx, audio_opts_.speech, audio_opts_.music); }

void App::apply_camera_page() {
    // The tactical FOV replaces TacticalCameras.xml's only once the player moved it off the default (tactical_fov_set_).
    gview_.camera().set_fov_deg(camera_.galactic_fov_deg);
    bview_.camera().set_fov_override(tactical_fov_set_ ? camera_.tactical_fov_deg : 0.0f);
    apply_camera_tuning();  // TacticalCameraMode + chord_orbit take effect immediately
    sync_control_bindings(ui_.hotkeys, camera_, ui_.bindings);  // OI host: hotkeys + queue modifier
}

void App::apply_gameplay_page() {
    apply_tooltip_config();    // HUD_GAPS §2.2: IDC_DELAY_TOOLTIPS -> Long_Encyclopedia_Delay
    apply_camera_tuning();     // legacy docs/re/P1_CAMERA_INPUT.md §3.1 mouse / scroll options
    apply_gameplay_options();  // alternate mouse, game speeds
}

void App::save_game_options() {
    if (options_path_.empty()) return;
    OptionsProfile p;
    p.audio = audio_opts_;
    p.gameplay = gameplay_;
    p.camera = camera_;
    p.tactical_fov_set = tactical_fov_set_;
    p.skirmish = skirmish_profile_;
    p.tutorials_played = tutorials_played_;
    ui_.hotkeys.save(p.keys);
    if (!save_options_profile(options_path_, p)) std::printf("options: %s not written\n", options_path_.c_str());
}

void App::apply_gameplay_options() {
    // IDC_ALTERNATE_MOUSE_CONTROLS (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §1.2): ground orders on the left button.
    orders_.set_alternate_mouse(gameplay_.alternate_mouse);
    // IDC_GAME_SPEED_SLIDER / IDC_STRATEGIC_GAME_SPEED_SLIDER (legacy docs/re/MAIN_LOOP.md §1.5): the speed table indices; wall-clock
    // pacing only. Retail sends them as GameOptions (39), which the port's command stream does not carry [port]: the
    // indices go straight to the pacing (a session start resets them to 2, so they are applied again then).
    // #469: IDC_ALTERNATE_MOUSE_CONTROLS makes the right button the camera's drag button: only an unmoved right press
    // is a click (the camera half is CameraTuning::alternate_mouse, App::option_tuning).
    if (live_input()) input_.set_exact_right_click(gameplay_.alternate_mouse);
    // #467: IDC_AUTORESOLVE, always auto-resolve the local player's galactic battles (the ConflictManager's Decide). Also
    // applied at every session start (app_session.cpp), a load included.
    if (session_ && session_->battles())
        session_->battles()->conflicts().config().always_auto_resolve = gameplay_.auto_resolve;
    if (session_ && live_input()) {
        sim::FrameSynchronizer& fs = session_->host().pacing();
        fs.set_tactical_speed(game_speed_index(gameplay_.game_speed));
        fs.set_galactic_speed(game_speed_index(gameplay_.strategic_speed));
    }
}

// legacy docs/re/ABILITIES_HARDPOINTS.md §2.3 "Autofire default at spawn": with IDC_ABILITIES_DEFAULT_TO_AUTOFIRE on, every new object of
// the local player gets SetAbilityAutofire (58) for each of its abilities with Supports_Autofire, through the command
// stream. [port] the host sees new objects in the local player's selection tree once per frame and sends one command
// per ability type for all of them (retail queues it per object at spawn).
void App::queue_default_autofire(std::vector<commands::EventData>& cmds) {
    if (!gameplay_.abilities_autofire || !live_input()) return;
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    const sim::TacticalBattle* tb = battle();
    const int32_t me = local_player();
    if (!tm || !tb || me < 0 || static_cast<uint32_t>(me) >= tm->trees().player_count()) return;
    tactical::QueryContext qc;
    const tactical::Aabb all{{-1e9f, -1e9f, -1e9f}, {1e9f, 1e9f, 1e9f}};
    std::vector<uint32_t> fresh;
    for (const tactical::EntityHandle id : tm->trees().player(static_cast<uint32_t>(me)).query_aabb(all, tactical::kSkipDead, qc))
        if (!std::binary_search(autofire_seen_.begin(), autofire_seen_.end(), id)) fresh.push_back(id);
    if (fresh.empty()) return;
    std::sort(fresh.begin(), fresh.end());
    const sim::LiveBattleReadView rv(*tb);  // #811
    for (uint32_t t = 1; t <= 75; ++t) {
        const auto type = static_cast<uint8_t>(t);
        std::vector<uint32_t> ids;
        for (const uint32_t id : fresh) {
            const auto oid = static_cast<tactical::abilities::ObjectId>(id);
            if (!rv.has_ability(oid, type) || rv.ability_autofire(oid, type)) continue;
            if (const tactical::abilities::UnitAbilityRecord* r = rv.ability_record(oid, type); r && r->supports_autofire) ids.push_back(id);
        }
        for (size_t at = 0; at < ids.size(); at += ui::OrderTranslator::kMaxSelect) {
            const size_t n = std::min(ids.size() - at, ui::OrderTranslator::kMaxSelect);
            commands::EventData e(commands::EventType::SetAbilityAutofire);
            e.set_ids("units", std::vector<uint32_t>(ids.begin() + static_cast<std::ptrdiff_t>(at),
                                                     ids.begin() + static_cast<std::ptrdiff_t>(at + n)));
            e.set("ability", t).set("on", 1u);
            cmds.push_back(std::move(e));
        }
    }
    std::vector<uint32_t> merged;
    std::merge(autofire_seen_.begin(), autofire_seen_.end(), fresh.begin(), fresh.end(), std::back_inserter(merged));
    autofire_seen_ = std::move(merged);
}

// ui1 t04 (HUD_GAPS §9.1, SCRIPT_GAPS §1.1 steps 4 / 5): the local player's space special weapon - a SPECIAL_WEAPON object
// (Special_Weapon_Index = the button icon) or a station with a special-weapon hard point (icon 2, "station turret").
// #431 (docs/re/SPACE_SPECIAL_WEAPON_UI.md, 0x2ad280 [H]): the aim pointer comes from Special_Weapon_Target_Action_Index,
// 0 for a station. [port] several: the first ready one in id order, else the first.
objects::ObjectId App::space_weapon(int32_t& icon, float& readiness, int32_t* pointer, bool* station, bool skip_stations) const {
    icon = -1;
    readiness = 0.0f;
    if (pointer) *pointer = 0;
    if (station) *station = false;
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    const sim::TacticalBattle* tb = session_ ? session_->battle() : nullptr;
    const int32_t me = local_player();
    if (!tm || !tb || !bview_.space() || me < 0 || static_cast<uint32_t>(me) >= tm->trees().player_count()) return objects::kNoObjectId;
    tactical::QueryContext qc;
    const tactical::Aabb all{{-1e9f, -1e9f, -1e9f}, {1e9f, 1e9f, 1e9f}};
    std::vector<uint32_t> ids;
    for (const tactical::EntityHandle id : tm->trees().player(static_cast<uint32_t>(me)).query_aabb(all, tactical::kSkipDead, qc))
        ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    const sim::LiveBattleReadView rv(*tb);  // #811
    const objects::ObjectStore& store = tm->primary();
    objects::ObjectId best = objects::kNoObjectId;
    for (const uint32_t u : ids) {
        const auto id = static_cast<objects::ObjectId>(u);
        int32_t ic = -1, pt = 0;
        float r = -1.0f;
        bool st = false;
        if ((rv.special_weapon_kinds(id) & tactical::abilities::kSwSpecialWeapon) != 0) {
            const objects::ObjectHandle h = store.find(id);
            if (!store.exists(h)) continue;
            ic = std::clamp(data_.types.get_int(store.type(h), "Special_Weapon_Index"), 0, 2);
            pt = special_weapon_pointer_index(data_.types.get_int(store.type(h), "Special_Weapon_Target_Action_Index"));
            r = rv.special_weapon_readiness(id, tb->frame());
        } else if (const float sr = rv.station_weapon_readiness(id); sr >= 0.0f) {
            ic = 2;
            r = sr;
            st = true;
        }
        if (ic < 0 || (st && skip_stations)) continue;
        if (best == objects::kNoObjectId || (readiness < 1.0f && r >= 1.0f)) {
            best = id;
            icon = ic;
            readiness = r;
            if (pointer) *pointer = pt;
            if (station) *station = st;
        }
    }
    return best;
}

// 0x346a80 / hotkey 22 in space: a ready weapon starts the aim (the button is disabled while none is ready, the hotkey
// then does nothing). #431 (docs/re/SPACE_SPECIAL_WEAPON_UI.md) [H]: a second press cancels a SPECIAL_WEAPON aim
// (0x491b40); the button sets a station's aim again (0x387d20(hp, 1)) and the hotkey never reaches a station, so a
// station aim stays. The hotkey aims a ready SPECIAL_WEAPON without the SpecialWeaponsAllowed test (the command's execute
// makes it).
void App::space_weapon_toggle(bool hotkey) {
    if (targeting_.picks().is(game::WorldPick::SpecialWeapon)) {
        if (!targeting_.picks().special_weapon_station()) targeting_.picks().end(game::WorldPick::SpecialWeapon);
        return;
    }
    const sim::TacticalBattle* tb = battle();
    int32_t icon = -1, pointer = 0;
    float ready = 0.0f;
    bool station = false;
    const objects::ObjectId w = space_weapon(icon, ready, &pointer, &station, hotkey);
    if (w == objects::kNoObjectId || ready < 1.0f || !tb || story_controls_locked()) return;
    if (!hotkey && !tb->special_weapons_allowed(local_player())) return;
    targeting_.picks().begin_special_weapon(w, pointer, station);  // one pick at a time: ends the running one silently
}

// IDC_MENU_CREDITS -> the credits roll (credits_roll.hpp) over the looping Movies.xml "Credits" movie, whose
// Has_Credits flag starts the credits music (#426, docs/re/CREDITS_ROLL.md: handler 0xc6590, roll setup 0x44e5a0 [H]).
// The menu dialogs close while it runs and the main menu comes back when it ends or is skipped. CreditsText_<LANGUAGE>.DAT
// of the loaded text language, else ENGLISH. Without the movie (no FFmpeg, no file) the roll runs over black [port].
void App::show_credits() {
    if (screen() != Screen::Menu || !data_.files) return;
    std::vector<uint8_t> bytes;
    const std::string lang = ui_.text.language.empty() ? std::string("ENGLISH") : ui_.text.language;
    if (!data_.files->read(ui::credits_path(lang), bytes) && !data_.files->read(ui::credits_path("ENGLISH"), bytes)) {
        ctl_.notes.push_back("credits: no CreditsText DAT");
        return;
    }
    std::vector<ui::CreditsLine> lines;
    if (!ui::parse_credits(bytes, lines) || lines.empty()) {
        ctl_.notes.push_back("credits: CreditsText DAT not readable");
        return;
    }
    ui_.gui.close_all();
    std::string err;
    credits_movie_ = full_movie_.open(data_, audio_, "Credits", true, &err);
    if (!credits_movie_) ctl_.notes.push_back("credits: no Credits movie (" + err + ")");
    credits_.start(std::move(lines), ui::credits_style(data_.db.constants()), now_s_, !credits_movie_);
}

void App::end_credits() {
    credits_.stop();
    if (credits_movie_ && full_movie_.name() == "Credits") full_movie_.stop(audio_);  // not a movie that replaced it
    credits_movie_ = false;
    open_main_menu();
}

}  // namespace alamo_game_app
