// alamo_game host, the options kept between runs (game_display.hpp OptionsProfile) and the gameplay options the
// sim host applies - alternate mouse controls, the tactical / galactic game speed and the abilities' default autofire.
#include "game_app.hpp"

namespace alamo_game_app {

void App::load_game_options() {
    // Live play only: smoke, replay and benchmark runs keep the defaults (machine and profile independent).
    menu_.options_path = live_input() && !bench_active() && opt_.visual_log.empty() ? default_options_profile_path() : std::string();
    if (!load_options_profile(menu_.options_path, menu_.options)) return;
    std::printf("options: %s\n", menu_.options_path.c_str());
    if (!menu_.options.keys.empty()) ui_.hotkeys.load(menu_.options.keys);
    apply_audio_page();
    apply_camera_page();  // also the key bindings (hotkeys + queue modifier)
    apply_gameplay_options();
}

// the apply hook of each options page (options_pages.hpp), called on the dialog's Accept and after a profile load.
void App::apply_audio_page() { audio_.set_volumes(menu_.options.audio.master, menu_.options.audio.sfx, menu_.options.audio.speech, menu_.options.audio.music); }

void App::apply_camera_page() {
    // The tactical FOV replaces TacticalCameras.xml's only once the player moved it off the default (menu_.options.tactical_fov_set).
    gview_.camera().set_fov_deg(menu_.options.camera.galactic_fov_deg);
    bview_.camera().set_fov_override(menu_.options.tactical_fov_set ? menu_.options.camera.tactical_fov_deg : 0.0f);
    apply_camera_tuning();  // TacticalCameraMode + chord_orbit take effect immediately
    sync_control_bindings(ui_.hotkeys, menu_.options.camera, ui_.bindings);  // OI host: hotkeys + queue modifier
}

void App::apply_gameplay_page() {
    apply_tooltip_config();    // HUD_GAPS §2.2: IDC_DELAY_TOOLTIPS -> Long_Encyclopedia_Delay
    apply_camera_tuning();     // legacy docs/re/P1_CAMERA_INPUT.md §3.1 mouse / scroll options
    apply_gameplay_options();  // alternate mouse, game speeds
}

void App::save_game_options() {
    if (menu_.options_path.empty()) return;
    menu_.options.store_keys(ui_.hotkeys);
    if (!save_options_profile(menu_.options_path, menu_.options)) std::printf("options: %s not written\n", menu_.options_path.c_str());
}

void App::apply_gameplay_options() {
    if (!opt_.visual_log.empty()) return;
    // IDC_ALTERNATE_MOUSE_CONTROLS (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §1.2): ground orders on the left button.
    session_ui_.orders.set_alternate_mouse(menu_.options.gameplay.alternate_mouse);
    // IDC_GAME_SPEED_SLIDER / IDC_STRATEGIC_GAME_SPEED_SLIDER (legacy docs/re/MAIN_LOOP.md §1.5): the speed table indices; wall-clock
    // pacing only. Retail sends them as GameOptions (39), which the port's command stream does not carry [port]: the
    // indices go straight to the pacing (a session start resets them to 2, so they are applied again then).
    // #469: IDC_ALTERNATE_MOUSE_CONTROLS makes the right button the camera's drag button: only an unmoved right press
    // is a click (the camera half is CameraTuning::alternate_mouse, App::option_tuning).
    if (live_input()) controls_.world.set_exact_right_click(menu_.options.gameplay.alternate_mouse);
    // #467: IDC_AUTORESOLVE, always auto-resolve the local player's galactic battles (the ConflictManager's Decide). Also
    // applied at every session start (app_session.cpp), a load included.
    if (session_ && session_->battles())
        session_->battles()->conflicts().config().always_auto_resolve = menu_.options.gameplay.auto_resolve;
    if (session_ && live_input()) {
        sim::FrameSynchronizer& fs = session_->host().pacing();
        fs.set_tactical_speed(game_speed_index(menu_.options.gameplay.game_speed));
        fs.set_galactic_speed(game_speed_index(menu_.options.gameplay.strategic_speed));
    }
    if (!session_ && game::live_session_host_ptr(session_ui_.live_sim)) {  // #2045: dedicated play, through the owner's controls
        (void)submit_control({game::ControlOpKind::SetAlwaysAutoResolve, menu_.options.gameplay.auto_resolve, game::SimHold::None});
        if (live_input()) {
            const auto speed = [](bool galactic, uint32_t index) {
                return game::ControlRequest{game::ControlOpKind::SetGameSpeed, galactic, game::SimHold::None, static_cast<int32_t>(index)};
            };
            (void)submit_control(speed(false, game_speed_index(menu_.options.gameplay.game_speed)));
            (void)submit_control(speed(true, game_speed_index(menu_.options.gameplay.strategic_speed)));
        }
    }
}

// legacy docs/re/ABILITIES_HARDPOINTS.md §2.3 "Autofire default at spawn": with IDC_ABILITIES_DEFAULT_TO_AUTOFIRE on, every new object of
// the local player gets SetAbilityAutofire (58) for each of its abilities with Supports_Autofire, through the command
// stream. [port] the host sees new objects in the local player's selection tree once per frame and sends one command
// per ability type for all of them (retail queues it per object at spawn).
void App::queue_default_autofire(std::vector<commands::EventData>& cmds) {
    if (!menu_.options.gameplay.abilities_autofire || !live_input()) return;
    if (!session_) {
        queue_published_autofire(cmds);  // #2069
        return;
    }
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    const sim::TacticalBattle* tb = battle();
    const int32_t me = local_player();
    if (!tm || !tb || me < 0 || static_cast<uint32_t>(me) >= tm->trees().player_count()) return;
    const uint64_t stamp = tm->primary().stamp();
    if (stamp == session_ui_.battle.autofire_stamp) return;
    session_ui_.battle.autofire_stamp = stamp;
    tactical::QueryContext qc;
    const tactical::Aabb all{{-1e9f, -1e9f, -1e9f}, {1e9f, 1e9f, 1e9f}};
    std::vector<uint32_t> fresh;
    for (const tactical::EntityHandle id : tm->trees().player(static_cast<uint32_t>(me)).query_aabb(all, tactical::kSkipDead, qc))
        if (!std::binary_search(session_ui_.battle.autofire_seen.begin(), session_ui_.battle.autofire_seen.end(), id)) fresh.push_back(id);
    if (fresh.empty()) return;
    std::sort(fresh.begin(), fresh.end());
    const sim::LiveBattleReadView rv(*tb);  // #811
    for (uint32_t t = 1; t <= 75; ++t) {
        const auto type = static_cast<uint8_t>(t);
        std::vector<uint32_t> ids;
        for (const uint32_t id : fresh) {
            const auto oid = static_cast<tactical::abilities::ObjectId>(id);
            if (rv.can_enable_autofire(oid, type)) ids.push_back(id);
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
    std::merge(session_ui_.battle.autofire_seen.begin(), session_ui_.battle.autofire_seen.end(), fresh.begin(), fresh.end(), std::back_inserter(merged));
    session_ui_.battle.autofire_seen = std::move(merged);
}

// #2069: dedicated play, from the owner's autofire candidates (each local unit's abilities at its first sight): one
// command per ability type for the units this App has not seen yet, as above.
void App::queue_published_autofire(std::vector<commands::EventData>& cmds) {
#ifdef ALAMO_GAME_HAVE_CONTROLS
    const auto pub = bview_.latest_publication();
    const auto hc = pub ? published_hud_copy(*pub) : nullptr;
    if (!hc || !hc->has_full_data() || pub->timing.tick == session_ui_.battle.autofire_stamp) return;
    session_ui_.battle.autofire_stamp = pub->timing.tick;
    auto& seen = session_ui_.battle.autofire_seen;
    std::vector<const game::AutofireCandidate*> fresh;
    for (const game::AutofireCandidate& c : hc->autofire())
        if (!std::binary_search(seen.begin(), seen.end(), c.id)) fresh.push_back(&c);
    if (fresh.empty()) return;
    for (uint32_t t = 1; t <= 75; ++t) {
        std::vector<uint32_t> ids;
        for (const game::AutofireCandidate* c : fresh)
            if (std::find(c->abilities.begin(), c->abilities.end(), static_cast<uint8_t>(t)) != c->abilities.end())
                ids.push_back(c->id);
        for (size_t at = 0; at < ids.size(); at += ui::OrderTranslator::kMaxSelect) {
            const size_t n = std::min(ids.size() - at, ui::OrderTranslator::kMaxSelect);
            commands::EventData e(commands::EventType::SetAbilityAutofire);
            e.set_ids("units", std::vector<uint32_t>(ids.begin() + static_cast<std::ptrdiff_t>(at),
                                                     ids.begin() + static_cast<std::ptrdiff_t>(at + n)));
            e.set("ability", t).set("on", 1u);
            cmds.push_back(std::move(e));
        }
    }
    for (const game::AutofireCandidate* c : fresh) seen.push_back(c->id);
    std::sort(seen.begin(), seen.end());
#else
    (void)cmds;
#endif
}

// #2069: App::tsw_press in dedicated play, from the owner's TSW facts.
void App::dedicated_tsw_press() {
#ifdef ALAMO_GAME_HAVE_CONTROLS
    const auto pub = bview_.latest_publication();
    const auto hc = pub ? published_hud_copy(*pub) : nullptr;
    const game::TacticalHudWeapons w = hc && hc->has_full_data() ? hc->meta().weapons : game::TacticalHudWeapons{};
    if (w.tsw == 0 || !w.tsw_local) return;
    if (!w.tsw_ready) {
        audio_.negative_feedback();
        return;
    }
    commands::EventData ev(commands::EventType::TacticalSuperWeapon);
    ev.set("weapon", w.tsw).set("op", 2);
    submit(std::move(ev), false);
    audio_.ui(data_.types.get_string(static_cast<objects::TypeIndex>(w.tsw_type), "TSW_SFXEvent_GUI_Bttton_Press"));
#endif
}

// #2069: the fleet-group lock hotkey's state in dedicated play, from the owner's fleet groups (the copy keeps the
// option and the battle's switch). Returns whether fleet groups are on.
bool App::dedicated_fleet_groups(bool& any, bool& all_locked) const {
#ifdef ALAMO_GAME_HAVE_CONTROLS
    const auto pub = bview_.latest_publication();
    const auto hc = pub ? published_hud_copy(*pub) : nullptr;
    if (!hc || !hc->fleet_groups_on()) return false;
    for (const ui::HudFleetGroup& g : hc->fleet_groups())
        for (const uint32_t id : session_ui_.orders.selection())
            if (std::binary_search(g.members.begin(), g.members.end(), id)) {
                any = true;
                all_locked = all_locked && g.locked;
                break;
            }
    return true;
#else
    (void)any;
    (void)all_locked;
    return false;
#endif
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
    if (!session_) {  // #2069: dedicated play reads the owner's pick (published with the tactical HUD copy)
#ifdef ALAMO_GAME_HAVE_CONTROLS
        const auto pub = bview_.latest_publication();
        const auto hc = pub ? published_hud_copy(*pub) : nullptr;
        if (!hc || !hc->has_full_data() || !bview_.space()) return objects::kNoObjectId;
        const game::TacticalHudWeapons w = hc->meta().weapons;
        const game::SpaceWeaponPick& p = skip_stations ? w.space_no_station : w.space;
        icon = p.icon;
        readiness = p.ready;
        if (pointer) *pointer = p.pointer;
        if (station) *station = p.station;
        return p.id != 0 ? static_cast<objects::ObjectId>(p.id) : objects::kNoObjectId;
#else
        return objects::kNoObjectId;
#endif
    }
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    const sim::TacticalBattle* tb = session_ ? session_->battle() : nullptr;
    const int32_t me = local_player();
    if (!tm || !tb || !bview_.space() || me < 0 || static_cast<uint32_t>(me) >= tm->trees().player_count()) return objects::kNoObjectId;
    const uint64_t frame = tm->frame();
    auto& cache = session_ui_.battle.space_weapon_cache;
    if (cache.frame == frame && cache.player == me && cache.skip_stations == skip_stations) {
        icon = cache.icon;
        readiness = cache.readiness;
        if (pointer) *pointer = cache.pointer;
        if (station) *station = cache.station;
        return cache.id;
    }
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
            r = rv.special_weapon_readiness(id, rv.frame());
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
    cache.frame = frame;
    cache.player = me;
    cache.skip_stations = skip_stations;
    cache.id = best;
    cache.icon = icon;
    cache.readiness = readiness;
    cache.pointer = pointer ? *pointer : 0;
    cache.station = station ? *station : false;
    return best;
}

// 0x346a80 / hotkey 22 in space: a ready weapon starts the aim (the button is disabled while none is ready, the hotkey
// then does nothing). #431 (docs/re/SPACE_SPECIAL_WEAPON_UI.md) [H]: a second press cancels a SPECIAL_WEAPON aim
// (0x491b40); the button sets a station's aim again (0x387d20(hp, 1)) and the hotkey never reaches a station, so a
// station aim stays. The hotkey aims a ready SPECIAL_WEAPON without the SpecialWeaponsAllowed test (the command's execute
// makes it).
game::SpaceAim App::space_aim(bool hotkey) const {
    game::SpaceAim aim;
    int32_t icon = -1;
    aim.id = space_weapon(icon, aim.ready, &aim.pointer, &aim.station, hotkey);
    return aim;
}

void App::space_weapon_toggle(bool hotkey) {
    std::optional<sim::LiveBattleReadView> rv;
    session_ui_.battle.targeting.toggle_aim(targeting_context(rv), space_aim(hotkey), hotkey);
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
        control().notes.push_back("credits: no CreditsText DAT");
        return;
    }
    std::vector<ui::CreditsLine> lines;
    if (!ui::parse_credits(bytes, lines) || lines.empty()) {
        control().notes.push_back("credits: CreditsText DAT not readable");
        return;
    }
    ui_.gui.close_all();
    std::string err;
    menu_.credits_movie = full_movie_.open(data_, audio_, "Credits", true, &err);
    if (!menu_.credits_movie) control().notes.push_back("credits: no Credits movie (" + err + ")");
    menu_.credits.start(std::move(lines), ui::credits_style(data_.db.constants()), now_s_, !menu_.credits_movie);
}

void App::end_credits() {
    menu_.credits.stop();
    if (menu_.credits_movie && full_movie_.name() == "Credits") full_movie_.stop(audio_);  // not a movie that replaced it
    menu_.credits_movie = false;
    open_main_menu();
}

}  // namespace alamo_game_app
