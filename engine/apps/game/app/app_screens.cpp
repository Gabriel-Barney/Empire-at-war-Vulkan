// alamo_game App: screens, panels, saves, battle prompts, holocron / encyclopedia, cursor (split from game_main.cpp).
#include "game_app.hpp"
#include "alamo/data/values.hpp"  // trim
#include "alamo/vfs/vfs.hpp"  // q6: the mod layer decides the buy list's [port interim rule]
#include "alamo/sim/l1_loaders.hpp"  // skirmish_option_defaults

namespace alamo_game_app {

// ------------------------------------------------------------------------------------------------ screens / panels
uint32_t App::display_planet_type(const galactic::GalacticSim& g, PlanetIndex p) const {
    const uint32_t own = p < g.planets().size() ? g.planets()[p].type : galactic::kNoIndex;
    if (!session_ || session_->spec().kind != SessionKind::Skirmish) return own;
    const uint32_t t = g.rules().find_type(skirmish_map_planet_type(g.rules(), session_->spec().skirmish_map, session_->skirmish_map_planet()));
    return t != galactic::kNoIndex ? t : own;
}

// [port: Gabriel] the window's monitor refresh rate (re-read every 2 s at 60 Hz: the window may move to another
// monitor) and the frame rate cap it sets for "Display refresh rate". Live play only: smoke / hidden runs are uncapped.
void App::update_display_rate(bool force) {
    if (!force && frames_ - refresh_checked_frame_ < 120) return;
    refresh_checked_frame_ = frames_;
    const uint32_t hz = monitor_refresh_hz(win_.native_handle());
    if (hz != refresh_hz_) std::printf("display: %u Hz\n", hz);
    refresh_hz_ = hz;
    const int32_t cap = opt_.frame_cap == ui::kFrameCapDisplay ? static_cast<int32_t>(refresh_hz_) : opt_.frame_cap;
    // BM2a: a real-time benchmark run uses its preset's cap (the fixed-frames mode never caps).
    const bool capped = live_input() || (bench_active() && !bench_fixed());
    limiter_.set_fps(capped && cap > 0 ? static_cast<uint32_t>(cap) : 0u);
}

// A new swap mode takes effect on a swapchain recreate (same size).
void App::set_present_mode(rhi::PresentMode m) {
    if (m == opt_.mode) return;
    opt_.mode = m;
    sc_.set_present_mode(m);
    gpu_.ring.wait_idle();
    sc_.recreate(win_.width(), win_.height());
    const VkPresentModeKHR pm = sc_.present_mode();
    std::printf("video: present mode %s\n", pm == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : pm == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "fifo");
}

void App::apply_display(const DisplayMode& m, std::wstring_view preferred_device) {
    std::string line;
    apply_display_mode(win_.native_handle(), m, &line, window_mode_, preferred_device);
    applied_mode_ = m;
    std::printf("video: %s\n", line.c_str());
    sync_exclusive_fullscreen();
}

void App::sync_exclusive_fullscreen() {
    const bool want = window_mode_ == ui::WindowMode::Fullscreen;
    sc_.set_exclusive_fullscreen(want);
    if (want == sc_.exclusive() || win_.minimized()) return;  // a minimized window gets it on its restore's recreate
    gpu_.ring.wait_idle();
    sc_.recreate(win_.width(), win_.height());
    if (want) std::printf("video: exclusive full screen %s\n", sc_.exclusive() ? "on" : ctx_.caps().full_screen_exclusive ? "refused" : "not offered by the driver");
}

void App::on_focus_lost() {
    win_.set_cursor_locked(false);
    router_.reset();
    session_ui_.battle.space_focus_latch.reset();
    session_ui_.battle.focus_selection_requested = false;
    if (bview_.active()) bview_.camera().clear_transient_state();
}

void App::on_activation_changed() {
    if (!win_.app_active()) on_focus_lost();
    if (window_mode_ != ui::WindowMode::Fullscreen || !live_input()) return;
    if (!win_.app_active()) {
        fullscreen_restore_device_ = display_device_name(win_.native_handle());
        minimize_window(win_.native_handle());
        restore_display_mode();
        std::printf("video: full screen left (another application is active)\n");
    } else if (applied_mode_.width && applied_mode_.height) {
        restore_window(win_.native_handle());
        apply_display(applied_mode_, fullscreen_restore_device_);
        fullscreen_restore_device_.clear();
        update_display_rate(true);
    }
}

// [port: Gabriel] render interpolation between the last two sim snapshots (InterpMode::Smooth), so motion stays smooth
// at any refresh rate / frame rate above the tick rate: alpha = time since the last tick over the last tick interval
// (clamped to 1..2 pacing periods). Smoke and hidden runs draw the current snapshot (alpha 1, the original behaviour).
float App::render_alpha() {
    if (bench_fixed()) return bench_alpha();  // BM2a: (counted frame within the tick + 1) / frames per tick
    // BM2a: a real-time benchmark interpolates like live play.
    if ((!live_input() && !bench_active()) || !session_ || last_tick_ms_ == prev_tick_ms_) return 1.0f;
    const uint32_t pace = session_->host().pacing().period_ms();
    const uint32_t period = std::clamp(last_tick_ms_ - prev_tick_ms_, pace, 2u * pace);
    return render::tick_alpha(static_cast<uint32_t>(ms_since(t0_)), last_tick_ms_, period);
}

bool App::skirmish_map_is_land(const std::string& map) const {
    if (skirmish_catalog_)
        if (const game::SkirmishMapEntry* e = game::find_skirmish_map(*skirmish_catalog_, map); e && (e->kind == 1 || e->kind == 2)) return e->kind == 1;
    return map.find("_LAND") != std::string::npos;
}

// Skirmish buy-units screen (IDD_SKIRMISH_BUY_UNITS_DIALOG). [port] a pre-battle screen (the original single-player
// skirmish has none, legacy docs/re/SKIRMISH_SETUP.md §2.7): 10000 credits; bought units replace the default fleet, none
// bought = the default fleet. The list is the original dialog's (game::skirmish_buy_list: cost > 0, Affiliation,
// Available_In_Skirmish or the map kind's build tab, not cinematic-only, named heroes only with the heroes option, most
// expensive first, no cap: the list box scrolls).
void App::open_buy_units(const SessionSpec& spec) {
    // with the "free starting units" option off (Fall of the Republic sets MP_Default_Free_Starting_Units = no) the
    // slots start without forces (SKIRMISH_SETUP §2 step 4) and the original allows no starting purchase (the flag's control
    // is IDC_ALLOW_STARTING_UNIT_PURCHASE, §2.7): the screen is skipped, as a bought fleet would never reach the map.
    const sim::BattleConfig::SkirmishOptions opts =
        spec.skirmish_options.set ? spec.skirmish_options : sim::skirmish_option_defaults(data_.db.constants());
    if (!opts.starting_units && !spec.attract && !spec.skirmish_hop) {
        std::printf("skirmish buy screen skipped: free starting units off, the slots start without forces\n");
        if (!start_session(spec)) open_main_menu();
        return;
    }
    // [port rule, Gabriel 2026-12-08: the buy screen is a vanilla-only port feature] with a mod layer (MODPATH= / STEAMMOD=)
    // the skirmish starts as retail's does, from the mod's default starting forces (Thrawn's Revenge has no such screen).
    if (data_.vfs && vfs::has_mod_layer(*data_.vfs) && !spec.attract && !spec.skirmish_hop) {
        std::printf("skirmish buy screen skipped: a mod is loaded, the slots start with their default forces\n");
        if (!start_session(spec)) open_main_menu();
        return;
    }
    pending_skirmish_ = spec;
    bought_.clear();
    buy_ = {};
    buy_.credits = opt_.smoke == "skirmish" ? 20000 : 10000;  // [smoke] room for a fleet larger than the space unit cap
    const bool land = skirmish_map_is_land(spec.skirmish_map);
    const uint32_t fac = data_.rules.find_faction(spec.skirmish.human_faction);
    game::SkirmishBuyOptions bo;
    // #65 t06 (legacy docs/re/SKIRMISH_SETUP.md §2.7 rows 0xef9f0 [H]): a named hero is listed only with the heroes option
    // (0x140b154bc bit 0), the staging screen's (SessionSpec::skirmish_options, else the GameConstants defaults).
    bo.heroes = opts.heroes;
    // [port interim rule, Gabriel 2026-11-04: mod-only port rules keep vanilla behaviour] with a mod layer (MODPATH=) only the
    // types some Tactical_Buildable_Objects_Multiplayer list names (drops Thrawn's Revenge's option / cheat / marker rows).
    bo.multiplayer_list_only = data_.vfs && vfs::has_mod_layer(*data_.vfs);
    for (const uint32_t t : game::skirmish_buy_list(data_.rules, data_.types, fac, land, bo)) {
        const galactic::TypeInfo& ti = data_.rules.types[t];
        ui::BuyUnitEntry e;
        e.type_index = t;
        e.type = ti.name;
        e.name = type_label(data_, ui_.text, t);
        e.cost = ti.build_cost;
        e.icon = type_icon(t);
        buy_.units.push_back(std::move(e));
    }
    std::printf("skirmish buy list: %zu rows (%s, %s)%s\n", buy_.units.size(), spec.skirmish.human_faction.c_str(), land ? "land" : "space",
                bo.multiplayer_list_only ? " [mod: Tactical_Buildable_Objects_Multiplayer types only]" : "");
    if (!info_.show_buy_units(buy_)) {  // no dialog in the script: start with the defaults
        if (!start_session(spec)) open_main_menu();
    }
}

void App::handle_screen_actions(const std::vector<ui::ScreenAction>& acts) {
    using K = ui::ScreenAction::Kind;
    for (const ui::ScreenAction& a : acts) {
        switch (a.kind) {
            case K::BuyUnit:
            case K::SellUnit:
                for (ui::BuyUnitEntry& u : buy_.units)
                    if (u.type == a.map) {
                        if (a.kind == K::BuyUnit && game::skirmish_buy_allowed(data_.rules, data_.types, u.type_index, u.owned, buy_.credits)) {
                            buy_.credits -= u.cost;
                            ++u.owned;
                            ++bought_[u.type];
                        } else if (a.kind == K::SellUnit && u.owned > 0) {
                            buy_.credits += u.cost;
                            --u.owned;
                            if (--bought_[u.type] == 0) bought_.erase(u.type);
                        }
                    }
                for (ui::BuyUnitEntry& u : buy_.units) u.can_buy = game::skirmish_buy_allowed(data_.rules, data_.types, u.type_index, u.owned, buy_.credits);
                info_.set_buy_units(buy_);
                break;
            case K::SellAllUnits:
                for (ui::BuyUnitEntry& u : buy_.units) {
                    buy_.credits += static_cast<int64_t>(u.cost) * u.owned;
                    u.owned = 0;
                    u.can_buy = true;
                }
                bought_.clear();
                info_.set_buy_units(buy_);
                break;
            case K::BuyUnitsDone: {
                SessionSpec s = pending_skirmish_;
                std::vector<std::string> units;
                for (const auto& [type, n] : bought_)
                    for (uint32_t k = 0; k < n; ++k) units.push_back(type);
                const bool land = skirmish_map_is_land(s.skirmish_map);
                if (!units.empty()) (land ? s.skirmish.ground_human : s.skirmish.units_human) = units;
                if (!start_session(s)) {
                    ctl_.notes.push_back("skirmish on " + s.skirmish_map + " did not start");
                    open_main_menu();
                }
                break;
            }
            case K::BuyUnitsBack: open_main_menu(); break;
            // #71 t08: SpecialAbility kind 3. [port] a pick GameSession refuses (the row stopped being pickable) closes the
            // panel and sends nothing; retail sends it and its executor plays the error sound (GALAB §7.6).
            case K::NeutralizeHero:
                if (session_ && (a.button < 0 || !session_->neutralize_hero(static_cast<size_t>(a.button)))) session_->close_special_dialog();
                break;
            case K::NeutralizeHeroCancelled:
            case K::SliceCancelled:
                if (session_) session_->close_special_dialog();
                break;
            // #71 t01: SpecialAbility kind 2 (REMAINING_GAPS 1.3.1); [port] a refused pick closes the panel. (The smoke's
            // panel_preview_ is a black-market preview: it never opens this dialog, so no preview check here.)
            case K::Slice:
                session_ui_.story_ui.generic("slice");
                session_ui_.story_ui.generic("slice_slot");  // 0x3e4450: the slot-bar form of the pick [M]  // STY1 t03 (0xf5d10 / 0x3e4450): the option was picked
                if (session_ && (a.button < 0 || !session_->slice_tech(static_cast<uint32_t>(a.button)))) session_->close_special_dialog();
                break;
            case K::StoryClosed:  // the story / tutorial dialog's Continue / close (0x1243f0, 0x105190)
                session_ui_.story_ui.generic("Continue_Tutorial");
                session_ui_.story_ui.generic("close_story_dialog");
                break;
            case K::StorySummaryClosed:
                session_ui_.story_summary_open = false;
                break;
            case K::TutorialContinue:  // IDC_CONTINUE closes the dialog and raises the story's generic trigger (4)
                session_ui_.story_ui.generic("Continue_Tutorial");
                break;
            case K::TutorialQuit: {  // IDC_QUIT_TO_MAIN asks TEXT_QUIT_SURE (yes / no); yes leaves the session
                ui::MessageBoxSpec m;
                m.tag = "tutorial_quit";
                m.caption = txt("TEXT_QUIT_SURE", U"Quit Current Game?");
                m.buttons = {txt("TEXT_YES", U"Yes"), txt("TEXT_NO", U"No")};
                screens_.show_message(m);
                break;
            }
            case K::BattleEndContinue:
                session_ui_.story_ui.generic("battle_end_closed");  // L1/S4 wave 1: legacy docs/re/STORY.md 4.1 step 6, GENERIC "battle_end_closed"
                if (session_ui_.transition.continue_game()) audio_.galactic_resume();  // the win / lose music ends with the screen
                if (session_ && session_->spec().kind == SessionKind::Skirmish) {
                    session_ui_.transition.skirmish_ended = true;
                    flow_.on(ScreenEvent::MainMenu);
                    if (opt_.smoke.empty()) session_.reset();  // smoke runs keep it for the CRC check
                    open_main_menu();
                }
                break;
            case K::MessageBoxResult:
                if (a.tag == "tutorial_quit") {
                    if (a.button == 0) {
                        end_session();
                        flow_.on(ScreenEvent::MainMenu);
                        open_main_menu();
                    }
                } else if (a.tag == "load_different_data") {  // Load anyway (button 0) / Cancel
                    const std::string path = std::exchange(pending_different_data_, std::string());
                    if (a.button == 0 && !path.empty() && load_save_file(path, nullptr, true))
                        screen_line(port_text(U"Loaded with different data: continuing it is not supported"), ui::Rgba8{255, 200, 64, 255});
                } else if (a.tag == "battle_choice") {  // [port] a scripted message-box prompt: button 1 = Auto-Resolve
                    answer_battle_prompt(a.button == 1);
                } else if (a.tag == "retry") {  // Lua Activate_Retry_Dialog: Retry restarts the session, Quit leaves it
                    if (a.button == 0 && session_) {
                        // Retry loads [AutoSave] (0x55b60); without one (no battle began yet) it restarts the session
                        const SessionSpec spec = session_->spec();
                        if (!saves_dir_.empty() && save_exists(saves_dir_, kAutoSaveName) && load_saved_game(kAutoSaveName)) break;
                        if (!start_session(spec)) open_main_menu();
                    } else {
                        end_session();
                        flow_.on(ScreenEvent::MainMenu);
                        open_main_menu();
                    }
                }
                break;
            case K::CampaignScoreClosed:  // the campaign is over: back to the main menu (smoke runs keep the session)
                flow_.on(ScreenEvent::MainMenu);
                if (opt_.smoke.empty()) end_session();
                ui_.front.set_in_game(false);
                open_main_menu();
                break;
            case K::StorySummaryGoal:  // GALACTIC_DIALOGS §2.2: a record chosen in the goal list -> refill with it
                if (a.button >= 0 && static_cast<size_t>(a.button) < session_ui_.summary_rows.size()) session_ui_.summary_entry = session_ui_.summary_rows[static_cast<size_t>(a.button)];
                open_story_summary();
                break;
            case K::InfoHintsToggled:  // ui4 t07 (HUD_GAPS §10.2): IDC_HINTS_CHECK switches every mode's advisor hints
                session_ui_.presenter.set_advisor_all(a.button == 1);
                break;
            case K::StorySummaryFilter:
                summary_completed_ = a.button == 1;
                session_ui_.summary_entry = 0;    // the tab's first row
                open_story_summary();  // refill
                break;
            // P4 host: the answer goes through the command stream; its result comes at the command phase
            // (GameSession::port_event). The story summary's Abandon is permanently disabled (P4_SIM_SYSTEMS §9.1).
            case K::AutoResolve:  // the retreat dialog's Autoresolve (tactical)
                if (session_ && session_->auto_resolve_battle()) ++tactical_auto_resolves_;
                std::printf("battle: auto-resolve requested\n");
                break;
            default: break;  // retreat (its command was sent), planet info / story / holocron closes: nothing to do
        }
    }
}

void App::show_battle_end(bool dialog) {
    ui::BattleEndInfo info;
    // ui3 t05 (GALACTIC_DIALOGS §3.1, the same IDD_BATTLE_END_DIALOG as after an auto-resolve): the winner is the ended
    // battle's result (CampaignBattles::last_battle_end, after an auto-resolve from tactical too), not a log string.
    const galactic::GalacticSim* g = galaxy();
    const sim::CampaignBattles* cb = session_ ? session_->battles() : nullptr;
    const sim::CampaignBattles::LastBattleEnd end = cb ? cb->last_battle_end() : sim::CampaignBattles::LastBattleEnd{};
    const int32_t me = local_player();
    std::string winner;  // the music's key: the loser's faction on a win, the winner's on a loss (0x28f250)
    if (end.valid) {
        info.victory = end.winner == me;
        const int32_t other = info.victory ? (end.winner == end.attacker ? end.defender : end.attacker) : end.winner;
        if (g && other >= 0 && static_cast<size_t>(other) < g->players().size()) {
            const uint32_t f = g->players()[static_cast<size_t>(other)].faction;
            if (f < g->rules().factions.size()) winner = g->rules().factions[f].name;
        }
    }
    info.title = info.victory ? txt("TEXT_WIN_BATTLE", U"You have won the battle!") : txt("TEXT_LOST_BATTLE", U"You have lost the battle!");
    // L1/S4 wave 1 (legacy docs/re/SCRIPT_GAPS.md 4.2): the local player lost a battle that ran a tactical plot set -> STORY_MISSION_LOST
    // to the galactic story, name = that plots file (the shipped Param1 values) [inferred: the original's "monitor
    // MISSION_LOST name" source is not specified].
    if (!info.victory && !session_ui_.battle_plots.empty()) session_ui_.story_ui.mission_lost(session_ui_.battle_plots);
    session_ui_.battle_plots.clear();
    info.planet = session_ui_.transition.place;  // QA U1: the localized place, never the log's map file name
    // Playtest QA D1 / V1: the ended battle's own records (the old per-frame map also kept the attract demo's losses and
    // missed the final tick's deaths).
    std::vector<game::BattleLossRecord> dead;
    if (session_ && session_->battles())
        for (const sim::TacticalBattle::RemovalRecord& r : session_->battles()->last_battle_losses()) dead.push_back({r.owner, r.object_type});
    const game::BattleKillCount kills = game::count_battle_kills(dead, local_player());  // t41: campaign score, final tick included
    session_ui_.tally.kills += kills.kills;
    session_ui_.tally.losses += kills.losses;
    // the battle time (TEXT_BATTLE_TIME, the battle's frames / 30), salvage (#1150: the bounty credits the battle paid the
    // local player, TEXT_SUMMARY_BOUNTY_COLLECTED), each side's lost credit value, the efficiency and the lost named
    // heroes' portraits (5 per side), by the auto-resolve screen's rules (battle_summary.hpp); types costing 0 are not
    // listed (§3.1).
    std::vector<game::ArUnitRecord> records;
    game::BattleLosses lost;
    for (const game::BattleLossRecord& d : dead) {
        if (d.owner < 0) continue;
        game::ArUnitRecord r;
        r.owner = d.owner;
        r.destroyed = true;
        r.cost = d.type < data_.rules.types.size() ? static_cast<int64_t>(data_.rules.types[d.type].build_cost) : 0;
        r.power = d.type < data_.rules.types.size() ? data_.rules.types[d.type].ai_combat_power : 0.0f;
        records.push_back(r);
        if (g && is_named_hero(*g, d.type)) {
            std::vector<std::string>& heroes = d.owner == me ? info.your_heroes : info.enemy_heroes;
            const std::string icon = type_icon(d.type);
            if (!icon.empty() && heroes.size() < 5 && std::find(heroes.begin(), heroes.end(), icon) == heroes.end()) heroes.push_back(icon);
        }
        if (r.cost > 0) ++lost[d.owner][d.type];
    }
    add_loss_rows(info, lost, me);
    const game::ArSummary sum = game::summarize_auto_resolve(records, me);
    info.battle_seconds = end.valid ? static_cast<int64_t>(end.frames / 30u) : -1;
    info.bounty = game::battle_end_bounty_shown(end.bounty_of(me), g && local_benefits_from_corruption(*g));
    info.your_loss_value = sum.loss_value[0];
    info.enemy_loss_value = sum.loss_value[1];
    info.your_efficiency = sum.efficiency[0];
    info.enemy_efficiency = sum.efficiency[1];
    info.can_save_replay = false;  // N1
    info.return_to_galactic = session_ && session_->spec().kind == SessionKind::Campaign;  // #1491: a skirmish exits
    if (!dialog) return;  // a linked battle's skip - the story and score bookkeeping above, no screen, no music
    // the dialog's music call (modes 9 / 10; no change when the declare already set that mode).
    audio_.battle_end(info.victory, winner);
    session_ui_.transition.summary(screens_.show_battle_end(info), false);
}

// GALACTIC_DIALOGS §3.1 step 2: IDD_BATTLE_END_DIALOG after the local player's auto-resolve (pauses: ticks wait for
// Continue). Title TEXT_WIN_BATTLE / TEXT_LOST_BATTLE, the planet, the battle time, salvage (TEXT_SUMMARY_BOUNTY_COLLECTED),
// both sides' lost units by type (the forces recorded at the choice that are gone now; types costing 0 skipped) with their
// credit values, the lost named heroes' icons (5 per side) and the combat efficiency. #1150: the time is 00:00:00,
// the salvage the conflict log's bounty for you, the efficiency from game::summarize_auto_resolve (battle_summary.hpp).
void App::show_auto_resolve_end(const galactic::ConflictLogEntry& e) {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return;
    const int32_t me = local_player();
    ui::BattleEndInfo info;
    info.victory = e.winner == me;
    info.title = info.victory ? txt("TEXT_WIN_BATTLE", U"You have won the battle!") : txt("TEXT_LOST_BATTLE", U"You have lost the battle!");
    info.planet = planet_label(data_, ui_.text, *g, e.planet);
    std::vector<game::ArUnitRecord> records;
    records.reserve(session_ui_.transition.auto_units.size());
    game::BattleLosses lost;
    for (const BattleTransition::AutoUnit& u : session_ui_.transition.auto_units) {
        const uint32_t t = static_cast<uint32_t>(u.type);
        const bool gone = !g->store().alive(u.h);
        game::ArUnitRecord r;
        r.owner = u.owner;
        r.destroyed = gone;
        r.cost = t < data_.rules.types.size() ? static_cast<int64_t>(data_.rules.types[t].build_cost) : 0;
        r.power = t < data_.rules.types.size() ? data_.rules.types[t].ai_combat_power : 0.0f;
        records.push_back(r);
        if (!gone) continue;
        if (is_named_hero(*g, t)) {
            std::vector<std::string>& heroes = u.owner == me ? info.your_heroes : info.enemy_heroes;
            const std::string icon = type_icon(t);
            if (!icon.empty() && heroes.size() < 5) heroes.push_back(icon);
        }
        if (r.cost <= 0) continue;  // §3.1: types costing 0 are not listed
        ++lost[u.owner][u.type];
    }
    session_ui_.transition.auto_units.clear();
    add_loss_rows(info, lost, me);
    const game::ArSummary sum = game::summarize_auto_resolve(records, me);
    // #1150 (0x89cca..0x89d18 [H]): every auto-resolve shows 00:00:00; the salvage is what this auto-resolve paid you.
    info.battle_seconds = 0;
    const int64_t collected = me == e.attacker ? e.attacker_bounty : me == e.defender ? e.defender_bounty : 0;
    info.bounty = game::battle_end_bounty_shown(collected, g && local_benefits_from_corruption(*g));
    info.your_loss_value = sum.loss_value[0];
    info.enemy_loss_value = sum.loss_value[1];
    info.your_efficiency = sum.efficiency[0];
    info.enemy_efficiency = sum.efficiency[1];
    info.can_save_replay = false;
    info.return_to_galactic = true;  // #1491: an auto-resolve is always on the galactic map (retail-425-autoresolve-results)
    // b0310 (legacy docs/re/AUDIO.md §2.3): a lost auto-resolve names the winner's faction, as the tactical battle end does, so the
    // faction's Music_Event_Tactical_Lose_Vs_Faction row is tried first.
    // keyed by the loser on a win, by the winner on a loss (0x28f250).
    std::string winner;
    if (const int32_t other = info.victory ? e.loser : e.winner; other >= 0 && static_cast<size_t>(other) < g->players().size()) {
        const uint32_t f = g->players()[static_cast<size_t>(other)].faction;
        if (f < g->rules().factions.size()) winner = g->rules().factions[f].name;
    }
    audio_.battle_end(info.victory, winner);
    session_ui_.transition.summary(screens_.show_battle_end(info), true);
    if (session_ui_.transition.end_open()) ++auto_results_;
    const bool attacker = e.attacker == me;
    std::printf("auto-resolve end: %s at %s, time 00:00:00, salvage %lld, units lost yours %u ($%lld) / enemy %u ($%lld), "
                "efficiency %d%% / %d%%, heroes lost %zu / %zu (sim combatants yours %u / enemy %u)\n",
                info.victory ? "victory" : "defeat", g->map().planets.name[e.planet].c_str(),
                static_cast<long long>(collected), sum.units_lost[0],
                static_cast<long long>(sum.loss_value[0]), sum.units_lost[1], static_cast<long long>(sum.loss_value[1]),
                sum.efficiency[0], sum.efficiency[1], info.your_heroes.size(), info.enemy_heroes.size(),
                attacker ? e.attacker_losses : e.defender_losses, attacker ? e.defender_losses : e.attacker_losses);
}

void App::add_loss_rows(ui::BattleEndInfo& info, const game::BattleLosses& lost, int32_t me) const {
    for (const auto& [owner, types] : lost)
        for (const auto& [t, n] : types) {
            ui::BattleEndUnit u;
            u.name = type_label(data_, ui_.text, t);
            u.icon = type_icon(t);
            u.count = n;
            (owner == me ? info.your_losses : info.enemy_losses).push_back(std::move(u));
        }
}

std::u32string App::txt(std::string_view id, std::u32string_view fallback) const {
    if (const std::u16string* s = ui_.text.find(id)) return ui::utf16_to_utf32(*s);
    return ui_.text.port_text(fallback);
}

std::u32string App::port_text(std::u32string_view english) const { return ui_.text.port_text(english); }

// [port] the faction's Text_ID (Factions.xml <Text_ID>; read, not built from the name), else its name.
std::u32string App::faction_label(int32_t player) const {
    const galactic::GalacticSim* g = galaxy();
    if (!g || player < 0 || static_cast<size_t>(player) >= g->players().size()) return {};
    const uint32_t f = g->players()[static_cast<size_t>(player)].faction;
    if (f >= g->rules().factions.size()) return {};
    const galactic::FactionRules& fr = g->rules().factions[f];
    if (const std::u16string* s = fr.text_id.empty() ? nullptr : ui_.text.find(fr.text_id)) return ui::utf16_to_utf32(*s);
    return ui::utf8_to_utf32(fr.name);  // a data name, shown as written
}

void App::screen_line(std::u32string text, ui::Rgba8 color) {
    if (text.empty()) return;
    std::printf("screen text: %s\n", utf8_of(text).c_str());
    ++screen_line_count_;
    session_ui_.screen_lines.push_back({std::move(text), color, now_s_});
    if (session_ui_.screen_lines.size() > 8) session_ui_.screen_lines.erase(session_ui_.screen_lines.begin());
}

// ------------------------------------------------------------------------------------------------ N1 / t09 saves
std::string App::session_title() const {
    if (!session_) return {};
    const SessionSpec& s = session_->spec();
    if (s.kind == SessionKind::Skirmish) return s.skirmish_map;
    if (const data::CampaignDef* c = data_.db.find_campaign(s.campaign); c && !c->text_id.empty() && ui_.text.find(c->text_id))
        return utf8_of(txt(c->text_id, {}));
    return s.campaign;
}

// A message box with up to three lines of `detail` (the reason a save / load failed), one OK button.
void App::save_message(std::u32string caption, const std::string& detail) {
    std::printf("saves: %s: %s\n", utf8_of(caption).c_str(), detail.c_str());
    ui::MessageBoxSpec m;
    m.tag = "save_message";
    m.caption = std::move(caption);
    std::string rest = detail;
    while (!rest.empty() && m.lines.size() < 3) {
        size_t cut = rest.size();
        if (cut > 64 && m.lines.size() < 2) {
            cut = rest.rfind(' ', 64);
            if (cut == std::string::npos || cut == 0) cut = 64;
        }
        m.lines.push_back(port_text(ui::utf8_to_utf32(rest.substr(0, cut))));  // the port's reason, in English
        rest.erase(0, std::min(rest.size(), cut + (cut < rest.size() && rest[cut] == ' ' ? 1u : 0u)));
    }
    m.buttons = {txt("TEXT_BUTTON_OK", U"Okay")};  // retail's English
    screens_.show_message(m);
}

// [port-text: retail's English for TEXT_SAVE_FAILED, its stand-in (the key is on the lines that use it)]
constexpr std::u32string_view kSaveFailed = U"Failed to save game. Check available disk space.";
constexpr std::u32string_view kCannotSave = U"The game cannot be saved now";  // [port-text: no retail key]

void App::save_game_as(const std::string& typed) {
    if (typed == kAutoSaveName) return;  // retail rejects the reserved name (the box is cleared, nothing saved)
    // [port-text: the detail lines go through port_text inside save_message]
    if (!session_ || demo_session()) return save_message(port_text(kCannotSave), "no game is running");
    // [port-text: the detail lines go through port_text inside save_message]
    if (saves_dir_.empty()) return save_message(txt("TEXT_SAVE_FAILED", kSaveFailed), "no saved games folder");
    std::string path, err;
    if (!save_game(*session_, saves_dir_, typed, session_title(), unix_now(), &path, &err)) {
        const bool refused = !session_->check_save().empty();  // cached: no second save
        save_message(refused ? port_text(kCannotSave) : txt("TEXT_SAVE_FAILED", kSaveFailed), err);
    } else {
        ++saves_written_;
        std::printf("saves: saved %s at tick %" PRIu64 "\n", path.c_str(), session_->host().frame());
        screen_line(txt("TEXT_SAVED_OK", U"Game Saved"), ui::Rgba8{255, 255, 255, 255});
    }
    ui_.front.refresh_saves();
}

// Load from the main menu or the in-game menu: the save is rebuilt and loaded into a new session first; only when that
// worked does it replace the running session (a failed load leaves the current game / menu as it was).
bool App::load_saved_game(const std::string& name) { return load_save_file(save_path(saves_dir_, name)); }

bool App::load_save_file(const std::string& path, const commands::CommandRecording* replay, bool allow_different_data) {
    std::string err;
    bool different_data = false;
    std::unique_ptr<GameSession> s =
        path.empty() ? nullptr : load_game(data_, *js_, path, &err, replay, nullptr, nullptr, allow_different_data, &different_data);
    if (!s && different_data && !replay) {
        // mcx3 t05 (D3): the save is this game's but its data (a mod's version) differs: offer Load anyway, and say that
        // continuing an outdated save on a newer mod version is not supported.
        std::printf("saves: %s: data differs: %s\n", path.c_str(), err.c_str());
        pending_different_data_ = path;
        ui::MessageBoxSpec m;
        m.tag = "load_different_data";
        m.caption = port_text(U"This save was made with other mod data");
        std::string first = err.size() > 120 ? err.substr(0, 117) + "..." : err;
        const size_t cut = first.size() > 64 ? first.rfind(' ', 64) : std::string::npos;
        if (cut != std::string::npos && cut > 0) {
            m.lines.push_back(port_text(ui::utf8_to_utf32(first.substr(0, cut))));
            m.lines.push_back(port_text(ui::utf8_to_utf32(first.substr(cut + 1))));
        } else {
            m.lines.push_back(port_text(ui::utf8_to_utf32(first)));
        }
        m.lines.push_back(port_text(U"Continuing an outdated save on a newer mod version is not supported."));
        m.buttons = {port_text(U"Load anyway"), txt("TEXT_BUTTON_CANCEL", U"Cancel")};
        screens_.show_message(m);
        return false;
    }
    if (!s) {
        // [port-text: the detail lines go through port_text inside save_message]
        save_message(port_text(U"The saved game could not be loaded"), path.empty() ? std::string("no save name") : err);
        return false;
    }
    if (s->loaded_with_different_data()) {  // D3: the session is marked; bugs in it are not port bugs
        std::printf("saves: %s loaded with different data (not supported)\n", path.c_str());
        ctl_.notes.push_back("loaded with different data: " + path + " (continuing an outdated save on a newer mod version is not supported)");
    }
    return enter_session(std::move(s), path, replay);
}

void App::delete_saved_game(const std::string& name) {
    std::string err;
    if (!delete_save(saves_dir_, name, &err)) save_message(port_text(U"The saved game could not be deleted"), err);
    else std::printf("saves: deleted %s\n", name.c_str());
    ui_.front.refresh_saves();
}

// #1615: report local losses and keep the player's requested battle results. A conquest is reported
// separately by the story's owner-change listener, including after an AI battle.
void App::auto_resolve_result(const galactic::GalacticSim& g, const galactic::ConflictLogEntry& e) {
    const int32_t me = local_player();
    const bool involved = e.attacker == me || e.defender == me;
    const bool chosen = session_ui_.transition.auto_result(e.planet, involved);
    if (!involved) return;
    const bool view_attacker = me == e.attacker;
    const uint32_t n_own = view_attacker ? e.attacker_losses : e.defender_losses;
    const uint32_t n_other = view_attacker ? e.defender_losses : e.attacker_losses;
    const bool land = e.kind == galactic::ConflictKind::Land;
    const bool win = e.winner == me;
    const std::u32string planet = planet_label(data_, ui_.text, g, e.planet);
    screen_line(ui::auto_resolve_text(&ui_.text, !land, win, ar_result_magnitude(win, n_own, n_other), faction_label(me), planet, n_own),
                ui::kAutoResolveTextColor);
    if (chosen)
        for (const BattleTransition::AutoUnit& u : session_ui_.transition.auto_units)
            if (!g.store().alive(u.h) && is_named_hero(g, static_cast<uint32_t>(u.type)))
                screen_line(ui::auto_resolve_hero_loss_text(&ui_.text, type_label(data_, ui_.text, u.type), planet), ui::kAutoResolveTextColor);
    if (chosen) show_auto_resolve_end(e);
}

// GALACTIC_DIALOGS §1: the battle-pending prompt for the head conflict (paused: the conflict manager holds the galactic
// pause in Vote; in single player only the auto-resolve option "overwhelming odds" times out, #472). Feed: the planet, space / land, the title, Begin-only when the story lock
// forbids auto-resolve (§1.4; [port] no tutorial lock / player flag source yet), each side's commander icon and stack
// depth (Ships_Per_Stack); the faction pending SFX and music.
// §1.5: Begin -> Fight = conflict state 3; Auto-Resolve (two-button prompt only) -> AutoResolve = state 6. No Retreat. SP
// auto-resolve has no progress dialog (§3.1): its result comes from the conflict log (auto_resolve_result).
void App::answer_battle_prompt(bool auto_resolve) {
    const auto choice = session_ui_.transition.answer(auto_resolve);
    if (choice == BattleTransition::Choice::None) return;
    if (choice == BattleTransition::Choice::Linked) {
        const bool sent = session_ && session_->begin_linked();
        std::printf("battle choice: begin (story link%s)\n", sent ? "" : ", not sent");
        return;
    }
    const bool ar = choice == BattleTransition::Choice::AutoResolve;
    const galactic::BattleChoice c = ar ? galactic::BattleChoice::AutoResolve : galactic::BattleChoice::Fight;
    const galactic::GalacticSim* g = galaxy();
    const galactic::ConflictInfo* head = session_ ? session_->conflict_head() : nullptr;
    const bool sent = session_ && session_->choose_battle(c);
    // #1250: the camera dollies to the planet first (the sim held), then the load screen (QA t11) opens
    if (sent && !ar && head) session_ui_.transition.fight(*this, *this, head->planet, head->kind == galactic::ConflictKind::Space);
    if (sent && ar && g && head) {
        ++auto_resolves_;
        session_ui_.transition.auto_started(head->planet);
        for (const int32_t side : {head->attacker, head->defender})
            for (const objects::ObjectHandle m : conflict_units(*g, *head, side)) session_ui_.transition.auto_units.push_back({side, g->store().type(m), m});
    }
    std::printf("battle choice: %s\n", ar ? "auto-resolve" : "begin");
}

void App::open_battle_prompt(const galactic::GalacticSim& g, const galactic::ConflictInfo& c) {
    session_ui_.transition.prompt = {};
    session_ui_.transition.prompt.planet = c.planet;
    session_ui_.transition.prompt.land = c.kind == galactic::ConflictKind::Land;
    session_ui_.transition.prompt.story_pending = session_->autoresolve_locked(c.planet, session_ui_.transition.prompt.land);
    const int32_t me = local_player();
    const int32_t enemy = c.attacker == me ? c.defender : c.attacker;
    auto icon = [this](uint32_t t) { return type_icon(t); };
    const uint32_t per = static_cast<uint32_t>(std::max(1, data_.db.constants().get_int("Ships_Per_Stack", 5)));
    const std::vector<objects::ObjectHandle> mine = conflict_units(g, c, me), theirs = conflict_units(g, c, enemy);
    session_ui_.transition.prompt.left = battle_force_summary(g, mine, icon, per);
    session_ui_.transition.prompt.right = battle_force_summary(g, theirs, icon, per);
    // a side without a hero portrait shows its faction's commander icon (land infantry / space fighter).
    auto faction_icon = [&g, this](int32_t p) -> std::string_view {
        if (p < 0 || static_cast<size_t>(p) >= g.players().size()) return {};
        const uint32_t fi = g.players()[static_cast<size_t>(p)].faction;
        return fi < g.rules().factions.size() ? g.rules().factions[fi].xml_text(commander_icon_tag(session_ui_.transition.prompt.land)) : std::string_view();
    };
    apply_commander_icon(session_ui_.transition.prompt.left, faction_icon(me));
    apply_commander_icon(session_ui_.transition.prompt.right, faction_icon(enemy));
    session_ui_.transition.prompt.title = planet_label(data_, ui_.text, g, c.planet) +
                    (session_ui_.transition.prompt.land ? txt("TEXT_TACTICAL_LAND_BATTLE_IS_PENDING", U": PLANETARY BATTLE IMMINENT!")
                                  : txt("TEXT_TACTICAL_SPACE_BATTLE_IS_PENDING", U": SPACE BATTLE IMMINENT!"));
    session_ui_.transition.prompt.planet_name = planet_label(data_, ui_.text, g, c.planet);
    // #472 (game::battle_prompt_rule): the advanced options' auto-resolve option.
    const data::GameConstants& gc = data_.db.constants();
    const BattlePromptRule rule = battle_prompt_rule(
        session_ui_.transition.prompt.story_pending, session_->spec().game_options, session_->spec().auto_resolve_option,
        static_cast<float>(gc.get_int("AutoResolveVoteDefaultTimeOut", 15)), gc.get_bool("AutoResolveVoteDefaultToTactical", false));
    // #999: SFXEvent_Land_Invasion_Commencing plays at the Land_Invade itself (galactic_announcement LandInvade), not here.
    if (!rule.auto_now) audio_.battle_pending(session_ui_.transition.prompt.land);  // "always" answers at once: no pending SFX for a prompt that never shows
    session_ui_.transition.open_prompt();  // the banner (GalacticHudFrame::battle) until Begin / Auto-Resolve
    ++choices_;
    if (session_ui_.transition.prompt.story_pending) ++prompts_story_;
    if (rule.timeout_s > 0.0f) {
        session_ui_.transition.prompt.vote_deadline = now_s_ + static_cast<double>(rule.timeout_s);
        session_ui_.transition.prompt.vote_auto = rule.timeout_auto;
    }
    if (rule.auto_now) answer_battle_prompt(true);
    std::printf("battle prompt: %s (%s, %s), yours %u units / %u stacks [%s], enemy %u units / %u stacks [%s]\n",
                utf8_of(session_ui_.transition.prompt.title).c_str(), session_ui_.transition.prompt.land ? "land" : "space", session_ui_.transition.prompt.story_pending ? "begin only" : "begin / auto-resolve",
                session_ui_.transition.prompt.left.units, session_ui_.transition.prompt.left.stacks, session_ui_.transition.prompt.left.icon.c_str(), session_ui_.transition.prompt.right.units, session_ui_.transition.prompt.right.stacks,
                session_ui_.transition.prompt.right.icon.c_str());
}

// story t13 (BT §2.9.3 step 2): a LINK_TACTICAL record with P13 = 1 waits behind the one-button pending banner (the
// story_pending_battle_shell, chosen because the linked-battle flag 0x140b30545 is set) with the galaxy paused; Begin
// (answer_battle_prompt) sends ResumeGame 51 and the record starts at the next hook. No auto-resolve, no force graphs (the
// single shell has none; a non-sandbox link takes no galactic units anyway).
void App::open_linked_banner(const galactic::GalacticSim& g, const sim::CampaignBattles::LinkedRecord& r) {
    session_ui_.transition.prompt = {};
    session_ui_.transition.prompt.planet = r.planet;
    session_ui_.transition.prompt.land = r.kind == galactic::ConflictKind::Land;
    session_ui_.transition.prompt.story_pending = true;
    session_ui_.transition.prompt.linked = true;
    session_ui_.transition.prompt.planet_name = planet_label(data_, ui_.text, g, r.planet);
    session_ui_.transition.prompt.title = session_ui_.transition.prompt.planet_name + (session_ui_.transition.prompt.land ? txt("TEXT_TACTICAL_LAND_BATTLE_IS_PENDING", U": PLANETARY BATTLE IMMINENT!")
                                                        : txt("TEXT_TACTICAL_SPACE_BATTLE_IS_PENDING", U": SPACE BATTLE IMMINENT!"));
    audio_.battle_pending(session_ui_.transition.prompt.land);
    session_ui_.transition.open_prompt();
    ++choices_;
    ++prompts_story_;
    ++linked_banners_;
    std::printf("battle prompt: %s (%s, story link, begin only, map %s)\n", utf8_of(session_ui_.transition.prompt.title).c_str(), session_ui_.transition.prompt.land ? "land" : "space",
                r.map.c_str());
}

// legacy docs/re/STORY.md §1.6 step 3 / GALACTIC_DIALOGS §2.1: a Story_Dialog event fired (its record is already in the sim's holocron
// list). Popup false (every shipped event): b_story_arc_g flashes, the faction's Default_Transmission_Message
// (TEXT_ENCYCLOPEDIA_HOLOCRON_UPDATED for every shipped faction; read from the local faction) is a white
// screen-text line, and SFXEvent_Mission_Added plays only when the event has Story_Dialog_SFX (no shipped event does).
// Popup true: the summary opens at this record instead.
void App::add_holocron_chapter(const StoryDialogMeta& meta, size_t lines) {
    HolocronChapter ch;
    ch.dialog = meta.dialog;
    ch.tag = meta.tag;
    ch.chapter = meta.chapter;
    ch.id = meta.holocron_id;
    session_ui_.holocron_chapters.push_back(std::move(ch));
    ++holocron_updates_;
    session_ui_.summary_entry = 0;  // the summary opens at the first (newest) row
    std::printf("holocron: chapter %d of %s added (%zu lines), tag %s%s%s\n", meta.chapter, meta.dialog.c_str(), lines, meta.tag.c_str(),
                meta.popup ? ", popup" : "", meta.sfx ? ", sfx" : "");
    if (meta.popup) {
        session_ui_.summary_auto_open.disarm();
        summary_completed_ = false;
        session_ui_.summary_entry = meta.holocron_id;
        open_story_summary();
        return;
    }
    session_ui_.holocron_flash = true;
    std::string msg = "TEXT_ENCYCLOPEDIA_HOLOCRON_UPDATED";
    for (const data::GameObjectRecord* rec : data_.db.find_game_objects(local_faction()))
        if (rec->type == "Faction") {  // [port-text: the XML element type, not shown]
            const std::string_view t = data::trim(rec->element.child_text("Default_Transmission_Message"));
            if (!t.empty()) msg = std::string(t);
            break;
        }
    screen_line(txt(msg, U"The mission holocron has been updated."), ui::Rgba8{255, 255, 255, 255});
    if (meta.sfx) audio_.faction_sfx("SFXEvent_Mission_Added");
}

// #320 (docs/re/RADAR_BLIPS_AND_BOX.md, 0x35f140 [H]): on land the camera box (the playable box) makes the radar rect the
// square about its centre; space keeps the playable box [M].
ui::RadarFieldPaint App::radar_world_box() const {
    ui::RadarFieldPaint box;
    if (const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr)
        if (tm->bounds().max.x - tm->bounds().min.x < 1.0e5f) {
            const tactical::Aabb& b = tm->bounds();
            if (!bview_.space()) return ui::radar_square_box(b.min.x, b.min.y, b.max.x, b.max.y);
            box.min_x = b.min.x;
            box.min_y = b.min.y;
            box.max_x = b.max.x;
            box.max_y = b.max.y;
        }
    return box;
}

// map1 t02 (MAP1_RADAR_TERRAIN_RE): the land radar's passability picture, built once per battle in the RadarMap.xml colours
// of the map's environment block (map info mini 0x06); no block (index >= 8) or a space battle: no picture. #69 t04: retail
// builds it at the land mode's activation and never repaints it, from the cells' EFFECTIVE flags [H] (radar_land_terrain),
// so begin_battle builds it from the grid as the setup left it, before any cinematic hides the HUD.
void App::build_radar_terrain() {
    const sim::TacticalBattle* b = battle();
    if (!b) return;
    session_ui_.battle.radar_terrain_built = true;
    session_ui_.battle.radar_terrain.clear();
    const std::string_view biome = ui::radar_biome(b->terrain_type());
    if (bview_.space() || b->is_space_battle() || biome.empty()) return;
    const ui::RadarFieldPaint box = radar_world_box();
    std::array<float, 4> camera_box{};  // #320: the land camera box = the playable box
    const sim::TacticalMode* tm = session_->host().modes().top_tactical();
    if (tm) camera_box = {tm->bounds().min.x, tm->bounds().min.y, tm->bounds().max.x, tm->bounds().max.y};
    session_ui_.battle.radar_terrain = radar_land_terrain(b->map(), sim::LiveBattleReadView(*b).passability(), radar_settings_.palette(biome), kRadarTerrainSize, box.min_x,
                                        box.min_y, box.max_x, box.max_y, tm ? &camera_box : nullptr);
}

void App::update_radar() {
    const render::FogRenderer& fog = bview_.fog();
    if (!bview_.active()) return;
    // Space asteroid fields (RadarMap.xml Space_Asteroid_Field_Color): the battle's SpaceFieldIndex, read once per battle.
    if (!session_ui_.battle.radar_fields_built) {
        if (const sim::TacticalBattle* b = battle()) {
            session_ui_.battle.radar_fields_built = true;
            if (bview_.space()) {
                // #1069: each field object's ellipse from its drawn model box (half extents, without Scale_Factor: 0x362580
                // copies the ModelClass box as is [H]) at its position.
                const sim::TacticalMode* tm = session_->host().modes().top_tactical();
                const objects::ObjectStore* st = tm ? &tm->primary() : nullptr;
                const RadarFieldBoxFn box = [this, st](int32_t id, float& x, float& y, float& hx, float& hy) {
                    if (!st) return false;
                    const objects::ObjectHandle h = st->find(static_cast<objects::ObjectId>(id));
                    if (!st->exists(h)) return false;
                    const ui::Vec3 e = bview_.type_half_extents(st->type(h), false);
                    const auto p = st->position(h);
                    x = p.x;
                    y = p.y;
                    hx = e.x;
                    hy = e.y;
                    return hx > 0.0f && hy > 0.0f;
                };
                session_ui_.battle.radar_fields = radar_asteroid_fields(sim::LiveBattleReadView(*b).space_fields(), box);
            }
            session_ui_.battle.radar_fields_dirty = !session_ui_.battle.radar_fields.empty();
        }
    }
    const bool fog_new = !fog.processed().empty() && fog.stats().uploads != session_ui_.battle.radar_fog_uploads;
    if (!fog_new && !session_ui_.battle.radar_fields_dirty) return;
    session_ui_.battle.radar_fog_uploads = fog.stats().uploads;
    session_ui_.battle.radar_fields_dirty = false;
    uint32_t w = 0, h = 0;
    std::span<const uint8_t> vis;
    if (!fog.processed().empty()) {
        w = fog.grid().width();
        h = fog.grid().height();
        if (static_cast<size_t>(w) * h != fog.processed().size()) return;
        vis = fog.processed();  // the FowGrid order (row 0 = max y), which RadarImage::build takes as is (#1143)
    }
    ui::RadarFieldPaint paint = radar_world_box();  // the radar's world box (build_tactical_hud's map_min / max)
    paint.fields = session_ui_.battle.radar_fields;
    paint.fill = radar_settings_.space_asteroid;
    paint.border = radar_settings_.space_asteroid_border;
    if (!bview_.space() && w > 0 && h > 0) {  // #320: land fog covers the playable box, inside the square radar rect
        const terrain::FowGridDesc& fd = fog.grid().desc();
        paint.fog_box = true;
        paint.fog_min_x = fd.x0;
        paint.fog_min_y = fd.y0;
        paint.fog_max_x = fd.x1;
        paint.fog_max_y = fd.y1;
    }
    if (!session_ui_.battle.radar_terrain_built) build_radar_terrain();  // normally built by begin_battle
    const uint32_t ts = session_ui_.battle.radar_terrain.empty() ? 0u : kRadarTerrainSize;
    radar_.build(kRadarTerrainSize, session_ui_.battle.radar_terrain, ts, ts, vis, w, h, bview_.space() ? radar_settings_.space_fow : radar_settings_.land_fow, paint);
    if (!radar_.empty()) gpu_.hud.set_dynamic_page(ui::kHudPageRadar, radar_.width(), radar_.height(), radar_.rgba(), radar_.generation());
}

// ---- information screens fed from the sim (game_info.hpp) ----

// Galactic-map screens each frame: data-chart samples, story dialogs fired since the last frame (GALACTIC_DIALOGS §2:
// the mission holocron; IDD_STORY_DIALOG only for random-plot offers), the battle prompt (§1), auto-resolve results (§3)
// and the campaign end (campaign score).
void App::galactic_screens() {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return;
    holo_.sample(*g);
    std::vector<StoryMovie> movies;
    std::vector<StoryDialogMeta> meta;
    sync_story_scripts(*session_, data_, session_ui_.story_scripts, session_ui_.story_loads);  // GALACTIC_DIALOGS §2.8: scripts load with their plots
    std::vector<ui::StoryDialogInfo> dialogs = new_story_dialogs(*session_, session_ui_.story_scripts, ui_.text, session_ui_.playback.dialog_cursor(), &movies, &meta);
    bool offer = false;  // a random-plot offer opened (its talking head plays in the dialog's portrait)
    for (size_t k = 0; k < dialogs.size(); ++k) {
        ui::StoryDialogInfo& i = dialogs[k];
        const StoryDialogMeta md = k < meta.size() ? meta[k] : StoryDialogMeta{};
        if (!md.random_plot) {
            add_holocron_chapter(md, i.lines.size());
            // #1479: play immediate DIALOG / SFX cues carried by non-random-plot Story_Dialog chapters.
            for (const ui::StoryDialogCue& c : i.cues) {
                if (c.at > 0.0) continue;
                if (c.kind == ui::StoryDialogCue::Kind::Speech) audio_.speech(c.event);
                else audio_.ui(c.event);
                ++story_cues_;
            }
            continue;
        }
        // ui ask 11: the talking head (MOVIE looped / MOVIE_ONCE) plays in the dialog's portrait: a GUI image page named
        // after the movie, filled with the movie's frames (StoryDialogInfo::image = that name).
        if (!movies.empty() && i.image.empty()) i.image = movies.front().name;
        if (info_.show_story(i)) {
            ++story_dialogs_;
            offer = true;
        }
    }
    for (const StoryMovie& m : movies) {
        if (!offer) break;  // [port] holocron chapters play no movie of their own; MULTIMEDIA rewards drive Movie_galactic
        std::string err;
        if (open_advisor_movie(m.name, m.loop, &err)) {
            light_loop_ = false;  // the talking head took the advisor slot
            story_movie_ = true;
            story_page_ = ui_.pages.page(m.name);
            // Marked loaded at once (the movie's size) so the page loader never looks for a texture of that name.
            if (story_page_ >= 0) ui_.pages.set_loaded(static_cast<uint16_t>(story_page_), advisor_movie_.width(), advisor_movie_.height());
        } else {
            std::fprintf(stderr, "story movie %s: %s\n", m.name.c_str(), err.c_str());
        }
    }
    // The open story dialog's script clock (wall time, presentation only): lines appear at their WAITs, SFX / DIALOG cues
    // play once.
    std::vector<ui::StoryDialogCue> cues;
    info_.update_story(now_s_, &cues);
    for (const ui::StoryDialogCue& c : cues) {
        if (c.kind == ui::StoryDialogCue::Kind::Speech) audio_.speech(c.event);
        else audio_.ui(c.event);
        ++story_cues_;
    }
    if (story_movie_ && !ui_.gui.find(ui::dlg::kStory)) {  // the talking head ends with its dialog
        advisor_movie_.stop(audio_);
        gpu_.hud.clear_image_page(kAdvisorPage);
        story_movie_ = false;
        story_page_ = -1;
    }
    if (session_ui_.story_summary_open && !ui_.gui.find(ui::dlg::kStorySummary)) session_ui_.story_summary_open = false;  // closed by Esc
    // [port: Gabriel, 2026-11-13; #1528] a new campaign opens the mission holocron at its first chapter, once no story
    // dialog, locked cinematic/setup or battle prompt is up; a campaign that adds no chapter in its first 300 unlocked
    // ticks never opens it.
    const bool summary_blocked =
        session_ui_.story_summary_open || story_controls_locked() || ui_.gui.find(ui::dlg::kStory) != nullptr || session_ui_.transition.choosing();
    if (session_ui_.summary_auto_open.step(session_->host().frame(), !session_ui_.holocron_chapters.empty(), summary_blocked)) {
        summary_completed_ = false;
        session_ui_.summary_entry = 0;  // the newest row
        open_story_summary();
        std::printf("holocron: opened at campaign start\n");
    }
    if (session_->battle_choice_pending() && !session_ui_.transition.choosing())
        if (const galactic::ConflictInfo* c = session_->conflict_head()) open_battle_prompt(*g, *c);
    // #472: "overwhelming odds" takes the vote's default answer after AutoResolveVoteDefaultTimeOut (wall clock).
    if (session_ui_.transition.vote_due(now_s_))
        answer_battle_prompt(session_ui_.transition.prompt.vote_auto);
    // the linked record's banner (it can also go down without Begin, e.g. a loaded save shows it again).
    if (session_ui_.transition.choosing() && session_ui_.transition.prompt.linked && !(session_->battles() && session_->battles()->linked_banner_up())) session_ui_.transition.dismiss_linked();
    if (!session_ui_.transition.choosing())
        if (const sim::CampaignBattles::LinkedRecord* r = session_->linked_banner_record()) open_linked_banner(*g, *r);
    if (const sim::CampaignBattles* b = session_->battles()) {
        const std::vector<galactic::ConflictLogEntry>& log = b->conflicts().log();
        while (session_ui_.transition.log_seen < log.size()) {
            const galactic::ConflictLogEntry& e = log[session_ui_.transition.log_seen++];
            if (e.how == 1) auto_resolve_result(*g, e);
        }
    }
    // q6 t34 (legacy docs/re/Q6_T27_ELIM_END_TIMING.md §2 [H]): a ready monitor shows the end screen only while no message box is up and
    // no Bink movie is open; the advisor hint texts hold it through the Light_Loop they keep open.
    if (session_->spec().kind == SessionKind::Campaign && !session_ui_.campaign_over && end_screen_clear())
        if (const int32_t o = galactic::victory_outcome(*g, local_player()); o != 0) show_campaign_end(o > 0);  // Int-verify
}

bool App::end_screen_clear() const {
    // [port] the hint text and the encyclopedia pop-up are tested themselves too, so the hold is the same when the Light_Loop
    // movie cannot open (no FFmpeg Bink decoder): in retail they hold the end screen only through that movie.
    return screens_.message_dialog().empty() && !full_movie_.playing() && !advisor_movie_.playing() &&
           !session_ui_.presenter.hint_up(now_s_) && ency_.stage() != ui::EncyclopediaPanel::Stage::Shown;
}

// a planet owner's name in the changed-hands line (the faction's Text_ID); [port] no player: "Neutral".
std::u32string App::owner_label(int32_t player) const {
    std::u32string s = faction_label(player);
    // [name-ok: display text fallback when the text file lacks TEXT_FACTION_NEUTRAL, not a faction rule]
    if (s.empty()) s = txt("TEXT_FACTION_NEUTRAL", U"Neutral");
    return s;
}

void App::show_campaign_end(bool victory) {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return;
    session_ui_.campaign_over = true;
    // ui1 t05 (legacy docs/re/GAME_SCORING.md §7): the dialog's values come from the GameScoring script (galactic stats, tactical = false).
    ScoringStats stats;
    {
        sim::SimHost& host = session_->host();
        double v = 0.0;
        std::string t;
        bool num = false;
        auto stat = [&](const char* id, double& out) {
            if (host.scoring_game_stat(local_player(), id, false, v, t, num) && num) {
                out = v;
                return true;
            }
            return false;
        };
        stats.ok = stat("IDC_MILITARY_EFFICIENCY_STATIC", stats.military) && stat("IDC_CONQUEST_EFFICIENCY_STATIC", stats.conquest) &&
                   stat("IDC_KILL_EFFICIENCY_STATIC", stats.kill);
        if (stats.ok && host.scoring_game_stat(local_player(), "IDC_TITLE_STATIC", false, v, t, num) && !num) stats.title_key = t;
    }
    ui::CampaignScoreInfo score = campaign_score(*session_, *g, ui_.text, victory, session_ui_.tally, stats);
    // mcx4 t14 (MCX4_T14_RE_ANSWERS "Faction.Victory_Text family"): the local faction's victory / defeat text (the list's
    // first line [M: the control]) and win / lose image (land or space by the unsynced UI random).
    if (const int32_t me = local_player(); me >= 0 && static_cast<size_t>(me) < g->players().size()) {
        const uint32_t fi = g->players()[static_cast<size_t>(me)].faction;
        if (fi < g->rules().factions.size()) {
            const galactic::FactionRules& fr = g->rules().factions[fi];
            const game::GameOverArt art = game::game_over_art(
                victory, game::game_over_pick_land(cine_.rng.range(0, 1)),
                fr.xml_text("Victory_Text"),       // ledger: consumes Faction.Victory_Text
                fr.xml_text("Defeat_Text"),        // ledger: consumes Faction.Defeat_Text
                fr.xml_text("Land_Win_Image"),     // ledger: consumes Faction.Land_Win_Image
                fr.xml_text("Space_Win_Image"),    // ledger: consumes Faction.Space_Win_Image
                fr.xml_text("Land_Lose_Image"),    // ledger: consumes Faction.Land_Lose_Image
                fr.xml_text("Space_Lose_Image"));  // ledger: consumes Faction.Space_Lose_Image
            if (!art.text_key.empty()) {
                const std::u32string t = txt(art.text_key, U"");
                if (!t.empty()) score.list.insert(score.list.begin(), t);
            }
            if (!art.image.empty()) score.image = std::string(art.image);
        }
    }
    if (!screens_.show_campaign_score(score)) ctl_.notes.push_back("campaign score dialog missing");
    {  // Music_Event_Strategic_Win / _Lose (mode 16); a lost campaign names the winner as the enemy faction, as
       // the battle end does (the _Vs_Faction row first).
        std::string winner;
        const galactic::VictoryResult vr = galactic::check_victory(*g);
        if (!victory && vr.winner >= 0 && static_cast<size_t>(vr.winner) < g->players().size()) {
            const uint32_t f = g->players()[static_cast<size_t>(vr.winner)].faction;
            if (f < g->rules().factions.size()) winner = g->rules().factions[f].name;
        }
        audio_.campaign_end(victory, winner);
        // #725 (0x92bb0 [H]): the winner faction's win / finale movies, then the Credits loop, behind the score dialog.
        game::CampaignEndMovies m;
        if (vr.winner >= 0 && static_cast<size_t>(vr.winner) < g->players().size()) {
            const uint32_t f = g->players()[static_cast<size_t>(vr.winner)].faction;
            if (f < g->rules().factions.size()) {
                const galactic::FactionRules& fr = g->rules().factions[f];
                m = game::campaign_end_movies(g->story_gates().campaign_victory_movie, static_cast<uint8_t>(vr.how),
                                              fr.xml_text("Superweapon_Win_Movie"),  // ledger: consumes Faction.Superweapon_Win_Movie
                                              fr.xml_text("Generic_Win_Movie"),      // ledger: consumes Faction.Generic_Win_Movie
                                              fr.xml_text("Finale_Movie"),           // ledger: consumes Faction.Finale_Movie
                                              fr.xml_text("Finale_Movie_2"),         // ledger: consumes Faction.Finale_Movie_2
                                              fr.xml_text("Post_Credits_Movie"));    // ledger: consumes Faction.Post_Credits_Movie
            }
        }
        session_ui_.end_movies = game::campaign_end_movie_chain(m);
        next_end_movie();
    }
    std::printf("campaign end: %s\n", victory ? "victory" : "defeat");
}

void App::next_end_movie() {
    while (!session_ui_.end_movies.empty() && !full_movie_.playing()) {
        const game::CampaignEndMovie m = std::move(session_ui_.end_movies.front());
        session_ui_.end_movies.erase(session_ui_.end_movies.begin());
        std::string err;
        if (!full_movie_.open(data_, audio_, m.name, m.loop, &err)) ctl_.notes.push_back("campaign end movie " + m.name + ": " + err);
    }
}

// The holocron (IDD_DROID_LOG / DATA_CHART / TECH_TREE_* / SUMMARY_SCREEN_*): every page's data from the galaxy, then
// the page; switching pages inside keeps the data (InfoScreens).
void App::open_holocron(ui::InfoPage page) {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return;
    ui::DroidLogInfo dl = holo_.droid_log(*session_, data_, ui_.text, session_ui_.droid_rows, session_ui_.droid_row_colors);
    dl.hints = session_ui_.presenter.any_advisor();  // HUD_GAPS §10.2: checked when any mode's advisor hints are on
    info_.set_droid_log(std::move(dl));
    info_.set_data_chart(holo_.chart(*g, data_, ui_.text));
    info_.set_tech_tree(holo_.tech_tree(*g, data_, ui_.hud_types, local_player(), false));
    info_.set_summary(holo_.summary(*g, data_, ui_.text, ui_.hud_types, local_player()));
    if (!info_.show_info(page)) ctl_.notes.push_back("holocron page missing");
}

// GALACTIC_DIALOGS §2.2 / §2.8: IDD_STORY_SUMMARY_DIALOG from the sim's holocron list (holocron_summary): the tab's
// records newest first, labelled by their chapter's first TEXT line, the selected record's chapter as the recap. Showing a
// record marks it read (0x1089e0; its row dims from now on). Opening stops the holocron flash and holds the ticks until it
// closes (the summary's galactic pause in single player).
void App::open_story_summary() {
    if (!session_) return;
    sync_story_scripts(*session_, data_, session_ui_.story_scripts, session_ui_.story_loads);
    HolocronSummaryView v = holocron_summary(*session_, session_ui_.story_scripts, ui_.text, summary_completed_, session_ui_.summary_entry);
    {  // the running campaign's Show_Completed_Tab
        const data::CampaignDef* c = data_.db.find_campaign(session_->spec().campaign);
        v.info.show_completed_tab = completed_tab_shown(c ? c->raw_value("Show_Completed_Tab") : std::string_view(), c != nullptr);  // ledger: consumes Campaign.Show_Completed_Tab
    }
    session_ui_.summary_rows = std::move(v.row_ids);
    if (v.info.selected >= 0 && static_cast<size_t>(v.info.selected) < session_ui_.summary_rows.size())
        session_ui_.summary_entry = session_ui_.summary_rows[static_cast<size_t>(v.info.selected)];
#ifdef ALAMO_SIM_HAVE_STORY
    if (v.selected_index != SIZE_MAX)
        if (sim::StorySession* story = session_->host().story()) story->mark_holocron_read(v.selected_index);
#endif
    if (!info_.show_story_summary(v.info)) {
        ctl_.notes.push_back("story summary dialog missing");
        return;
    }
    session_ui_.holocron_flash = false;
    session_ui_.story_summary_open = true;
}

bool App::story_controls_locked() const {
#ifdef ALAMO_SIM_HAVE_STORY
    if (session_ui_.presenter.controls_locked()) return true;  // the LOCK_CONTROLS reward (distinct from the Lua call, §5.1)
    if (sim::StorySession* story = session_ ? session_->host().story() : nullptr)
        if (const lua::PresentationLog* log = story->presentation()) return log->state().controls_locked;
#endif
    return false;
}

// #1056 (docs/re/STORY_OVERLAY_KEYS_AND_SAVE.md): the key-down handler 0x61fe0 asks the story overlay first (0x44b3a0), which
// eats every key but Esc while its +0x81 byte (0x140a28c91) is set and no GUI dialog is open, so the hotkey dispatch 0x63f00
// (QuickSave, QuickLoad, control groups, abilities) never sees them [H]. The byte is the Lua Lock_Controls (0x543060) or, at a
// story-linked battle's start, its P11 (0x52d10). Not the LOCK_CONTROLS reward, which is another byte (0x140b30392).
bool App::story_keys_swallowed() const {
    if (ui_.gui.has_focus()) return false;
    if (story_.linked().input_held()) return true;
#ifdef ALAMO_SIM_HAVE_STORY
    if (sim::StorySession* story = session_ ? session_->host().story() : nullptr)
        if (const lua::PresentationLog* log = story->presentation()) return log->state().controls_locked;
#endif
    return false;
}

// Encyclopedia pop-up for what the cursor is over (presentation only): galactic = a planet (its type), battle = the
// nearest object whose screen position is within 24 px of the cursor [port]. Delays from the panel's TooltipConfig.
// #1030 (0x2e2910 with force 1, 0x308890 zoomed, 0x2ff5a0 [H]): in the planet close-up (organiser shown, planet map
// closed) the selected planet's pop-up is drawn every frame at the planet_info button, with no hover or delay, when the
// planet is revealed (raw byte D +0x2c9). Same content as the planet's hover pop-up.
void App::build_closeup_planet_popup(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    if (screen() != Screen::Galactic || !gview_.attached() || !gview_.camera().zoomed() || session_ui_.selected_planet == 0 || session_ui_.planet_map_open)
        return;
    const galactic::GalacticSim* g = galaxy();
    if (!g) return;
    const PlanetIndex pi = planet_index(*g, session_ui_.selected_planet);
    if (pi == kInvalidPlanet || !g->planet_revealed_raw(pi)) return;
    const std::optional<ui::Vec2f> at = ui_.galactic_hud.planet_info_anchor();
    const objects::ObjectHandle h = g->planets()[pi].object;
    if (!at || !g->store().alive(h)) return;
    const objects::TypeIndex t = g->store().type(h);
    if (t == objects::kNone || t >= data_.types.size()) return;
    ui::EncyclopediaEntry e = encyclopedia_entry(data_, ui_.text, ui_.hud_types, t);
    planet_popup_state(*g, pi, e);
    if (ency_.build_pinned(dl, canvas, e, *at, ui_.faction_alt()).x > 0.0f) ++ency_shown_;
}

// #1030 (0x2e2910 -> 0x2eb890 / 0x2ec0b0 [H]):
//   emblem   g_planet_fleet's Icon_Alternate_Texture_Name at the owner's 0x3d18f0 index (galactic_faction_icon);
//   income   "$ %d" of round(0x3f9610): Planet_Income now with the CreditIncome visibility (0x50b2a0), else the planet's base
//            value; shown only when > 0;
//   destroyed  TEXT_ENCYCLOPEDIA_PLANET_DESTROYED instead of the description, no weather icon;
//   pips     space: the starbase level while StarbaseLevel (0x50c420) is visible, of Max_Space_Base (0x372780); land:
//            0x3f8af0 (planet data +0x160 while the ground base level > 0 [M: read as the live special structures]) while
//            GroundBaseLevel (0x50b840) is visible, of Special_Structures_Land (0x372740) [port: the per-planet overrides
//            +0x230 / +0x238 are not kept]; in the faction <Color> of the owner the local player sees (0x50bf10), else
//            the Neutral faction's.
void App::planet_popup_state(const galactic::GalacticSim& g, PlanetIndex pi, ui::EncyclopediaEntry& e) const {
    using PI = galactic::GalacticSim::PlanetInfo;
    if (pi >= g.planets().size()) return;
    const galactic::PlanetState& ps = g.planets()[pi];
    const int32_t me = local_player();
    e.icon.clear();
    if (const int32_t fx = galactic_faction_icon(g, ps.owner); fx >= 0)
        if (const ui::CommandBarComponent* c = ui_.components.get("g_planet_fleet"); c && static_cast<size_t>(fx) < c->icon_alternate_texture.size())
            e.icon = c->icon_alternate_texture[static_cast<size_t>(fx)];
    const galactic::TypeInfo* ti = ps.type < g.rules().types.size() ? &g.rules().types[ps.type] : nullptr;
    int64_t income = 0;
    if (g.can_see_planet_info(me, pi, PI::CreditIncome))
        income = static_cast<int64_t>(std::lround(g.planet_income_net_preview(pi)));
    else if (ti)
        income = ps.destroyed ? ti->destroyed_credit_value : ps.base_value;
    e.cost = income > 0 ? ui::utf8_to_utf32("$ " + std::to_string(income)) : std::u32string();
    if (ps.destroyed) {
        e.abilities.clear();
        e.description = ui::text_or_port(&ui_.text, "TEXT_ENCYCLOPEDIA_PLANET_DESTROYED", U"Destroyed");
    }
    const objects::ObjectStore& st = g.store();
    int32_t structures = 0;
    for (const objects::ObjectHandle h : ps.structures) structures += st.alive(h) ? 1 : 0;
    ui::EncyclopediaEntry::PipRow space{"i_bar_icons_space.tga", 0, ti ? ti->max_space_base : 0};
    if (g.can_see_planet_info(me, pi, PI::StarbaseLevel)) space.filled = ps.starbase_level;
    ui::EncyclopediaEntry::PipRow land{"i_bar_icons_land.tga", 0, ti ? ti->ground_structure_slots : 0};
    if (g.can_see_planet_info(me, pi, PI::GroundBaseLevel) && g.ground_base_level(pi) > 0) land.filled = structures;
    e.pip_rows = {space, land};
    e.pip_color = faction_rgba(g, g.map_owner(me, pi), false, ui::Rgba8{192, 192, 192, 255});
    // #724 (0x2e2910 [H]): a corrupted planet seen by a faction without Benefits_From_Corruption gets a subtitle under the
    // head in the Corrupt_Side_Name faction's colour (0x33e340(faction, 1)). [port] drawn as the first, centred row.
    if (ps.corruption != galactic::kCorruptionNone && !local_benefits_from_corruption(g)) {
        ui::EncyclopediaRow r;
        r.center = ency_text(ui_.text, corrupted_planet_subtitle(corruption_art(data_), ps.corruption));
        r.color = corrupt_side_rgba(g);
        e.rows.insert(e.rows.begin(), std::move(r));
    }
}

// #724 / #1486: a text id through the MasterTextFile (unescaped for \n/\t), else the id itself.
std::u32string App::ency_text(const ui::TextDatabase& text, std::string_view id) {
    if (const std::u16string* s = text.find(id)) return ui::gui_unescape(ui::utf16_to_utf32(*s));
    return ui::utf8_to_utf32(std::string(id));
}

// #724: the colour of the faction GameConstants Corrupt_Side_Name names (its first player's, else the faction table's
// <Color>); white when there is none.
ui::Rgba8 App::corrupt_side_rgba(const galactic::GalacticSim& g) const {
    const std::string_view side = g.rules().constants.corrupt_side_name;
    for (size_t p = 0; p < g.players().size(); ++p)
        if (const uint32_t f = g.players()[p].faction; f < g.rules().factions.size() && ascii_iequals(g.rules().factions[f].name, side))
            return faction_rgba(g, static_cast<int32_t>(p), false, ui::Rgba8{255, 255, 255, 255});
    materials::float4 c;
    if (!render::faction_map_color(faction_colors_, side, c)) return ui::Rgba8{255, 255, 255, 255};
    auto to8 = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return {to8(c.x), to8(c.y), to8(c.z), 255};
}

// #724 (0x2e0c20, g_corruption_icon [H]): the pop-up of a planet's corruption icon - for a corrupted planet the type's
// requirement icon, Corruption_Planet_Icon_Encyclopedia_Name and _Desc; for an uncorrupted one (shown to a
// Benefits_From_Corruption faction) the saboteur icon and TEXT_CORRUPTION_ENCYCLOPEDIA_TITLE.
std::optional<ui::EncyclopediaEntry> App::corruption_icon_entry(uint32_t planet_id) const {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return std::nullopt;
    const PlanetIndex pi = planet_index(*g, planet_id);
    if (pi == kInvalidPlanet) return std::nullopt;
    const int32_t type = g->planets()[pi].corruption;
    if (type == galactic::kCorruptionNone && !local_benefits_from_corruption(*g)) return std::nullopt;
    const CorruptionChoiceTip tip = corruption_icon_tip(corruption_art(data_), type);
    ui::EncyclopediaEntry e;
    e.icon = std::string(tip.icon);
    e.header = ency_text(ui_.text, tip.title_id);
    if (!tip.body_id.empty()) e.description = ency_text(ui_.text, tip.body_id);
    if (type == galactic::kCorruptionNone) {  // #724 (0x2ed780 [H]): the planet's corruption requirements
        const CorruptionChoiceArt art = corruption_art(data_);
        e.req_header = art.enc_header;
        e.req_backdrop = art.enc_backdrop;
        e.req_complete = art.enc_complete;
        e.req_incomplete = art.enc_incomplete;
        e.req_left_edge = art.enc_left_edge;
        e.req_spacing = art.enc_spacing;
        e.req_title = ency_text(ui_.text, "TEXT_CORRUPTION_REQUIREMENT");
        e.req_title_color = corrupt_side_rgba(*g);
        e.req_footer = ency_text(ui_.text, "TEXT_TOOLTIP_CLICK_FOR_MORE_INFO");
        const int32_t me = local_player();
        for (const galactic::CorruptionChoiceDef& c : g->corruption_choices(pi)) {
            if (c.type < 0) continue;
            const galactic::CorruptionRequirements r = g->corruption_requirements(me, pi, c);
            CorruptionReqInput in;
            in.type = c.type;
            in.cost = static_cast<int32_t>(std::lround(c.credit_cost));
            in.credits = me >= 0 ? g->credits(me) : 0.0f;
            in.mission_type = c.required_mission;
            in.mission_have = r.mission_have;
            in.mission_need = r.mission_need;
            if (!c.required_unit_types.empty() && c.required_unit_types.front() < ui_.hud_types.size())
                in.unit_icon = ui_.hud_types[c.required_unit_types.front()].icon_name;
            in.units_have = r.units_have;
            in.units_need = r.units_need;
            in.planets_have = r.planets_have;
            in.planets_need = r.planets_need;
            e.req_rows.push_back(corruption_req_row(art, in));
        }
    }
    return e;
}

void App::build_encyclopedia(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    build_closeup_planet_popup(dl, canvas);
    if (ui_.gui.has_focus()) {
        tooltip_trigger_fleet_ = 0;
        ency_.update(-1, 0, now_s_);
        return;
    }
    const int32_t mx = input_.mouse_x(), my = input_.mouse_y();
    uint32_t object = 0;
    objects::TypeIndex type = objects::kNone;
    int32_t price = -1;  // #1137: a hovered build pad's price
    const uint32_t w = targets_.width, h = targets_.height;
    uint32_t stack_fleet = 0;  // a fleet under the cursor (map fleet in transit or a planet's fleet button)
    bool stack_land = false;
    if (screen() == Screen::Galactic && gview_.attached() && !ui_.gui.hit(mx, my)) {  // HUD_GAPS §6: not under a dialog
        const ui::View v = ui::make_view(gview_.camera_params(w, h), w, h);
        const std::vector<ui::PickSphere> items = gview_.pick_items();
        stack_fleet = ui_.galactic_hud.stack_under(static_cast<float>(mx), static_cast<float>(my), stack_land);
        const auto fhit = ui::pick_spheres(items, ui::pixel_ray(v, mx, my));
        // #471 (0x2f1130 [H]): a fleet object on the map has a tooltip (and fleet_tooltip) only when it is the local player's.
        if (stack_fleet == 0 && routed_.hover_component < 0 && fhit && items[*fhit].kind == ui::PickKind::Fleet && own_fleet(items[*fhit].id))
            stack_fleet = items[*fhit].id;
        // #1030 (0x2e2910 [H]): no planet hover pop-up in the planet close-up (the pinned one shows instead).
        if (const auto hit = fhit; hit && items[*hit].kind == ui::PickKind::Planet && !gview_.camera().zoomed()) {
            object = items[*hit].id;
            for (const render::GalacticPlanetSnap& p : gview_.frame().planets)
                if (static_cast<uint32_t>(p.id) == object) type = p.type;
        }
        // #1030 (0x2f0af0 [H]): a planet's map weather icon has the weather's own pop-up.
        if (const uint32_t wp = routed_.hover_component < 0 ? ui_.galactic_hud.weather_under(static_cast<float>(mx), static_cast<float>(my)) : 0u;
            wp != 0 && stack_fleet == 0) {
            object = kEncyWeatherKey | wp;
            type = objects::kNone;
            for (const render::GalacticPlanetSnap& p : gview_.frame().planets)
                if (static_cast<uint32_t>(p.id) == wp) type = p.type;
        }
        // #724 (0x2e0c20 [H]): a planet's status-row corruption icon has its own pop-up.
        if (const uint32_t cp = routed_.hover_component < 0 ? ui_.galactic_hud.corruption_under(static_cast<float>(mx), static_cast<float>(my)) : 0u;
            cp != 0 && stack_fleet == 0) {
            object = kEncyCorruptIconKey | cp;
            type = objects::kNone;
            for (const render::GalacticPlanetSnap& p : gview_.frame().planets)
                if (static_cast<uint32_t>(p.id) == cp) type = p.type;
        }
    } else if (screen() == Screen::Battle && bview_.active()) {
        // HUD_GAPS §2.2: the hover pick of build_tactical_hud (the world pick; reticle owner kept).
        for (const ui::HudUnit& u : hud_units_)
            if (u.id == session_ui_.battle.hover_ship && session_ui_.battle.hover_ship != 0 && !u.fog_hidden && !u.stealthed && u.type < data_.types.size()) {
                object = u.id;
                type = u.type;
            }
    }
    if (routed_.hover_component >= 0) object = 0;  // over the HUD: no world pop-up
    // ui1 t03 / #471 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md "t13"): a fleet stack shows the fleet summary and fires the
    // story trigger fleet_tooltip, a land-forces stack the land summary and land_tooltip (once per hovered stack). The
    // pop-up's subject is the stack key (fleet_summary_entry): the fleet's id, or kEncyLandKey | the planet's id.
    const bool summary = stack_fleet != 0;  // the entry is built for the shown subject below
    if (summary) object = stack_land ? (kEncyLandKey | stack_fleet) : stack_fleet;
    {
        const uint32_t key = stack_fleet == 0 ? 0u : (stack_fleet ^ (stack_land ? 0x80000000u : 0u));
        if (key != 0 && key != tooltip_trigger_fleet_) session_ui_.story_ui.generic(stack_land ? "land_tooltip" : "fleet_tooltip");
        tooltip_trigger_fleet_ = key;
    }
    if (type == objects::kNone && !summary) object = 0;
    int32_t component = -1;
    // FIXPASS_GALACTIC §2.2 hover: a good hero slot shows its hero's pop-up.
    if (hero_panel_.open() && hero_panel_.hover_component() >= 0 && hero_panel_.hover_hero() != 0)
        for (const auto& [id, t] : hero_types_)
            if (id == hero_panel_.hover_hero()) {
                component = hero_panel_.hover_component();
                object = id;
                type = t;
            }
    // #724 (0x2e0c20 [H]): a hovered corruption choice button (corrupt_button_icon_a/b/c) shows its choice's pop-up.
    if (component < 0 && corruption_.open() && corruption_.hover_component() >= 0) {
        component = corruption_.hover_component();
        object = kEncyCorruptKey | static_cast<uint32_t>(corruption_.hover_option());
        type = objects::kNone;
    }
    // ui4 t07 (HUD_GAPS §2.2): a hovered build pad or queue hologram shows its type's pop-up (keyed kEncyTypeKey | type: it
    // has no object), an organiser / land-forces unit pad its unit's.
    if (component < 0 && screen() == Screen::Galactic && routed_.hover_component >= 0) {
        constexpr uint32_t kEncyTypeKey = 0xE0000000u;  // [port] above every object id the sim hands out
        ui::GalacticHud::PadSubject ps;
        if (ui_.galactic_hud.pad_subject(routed_.hover_component, ps)) {
            objects::TypeIndex t = objects::kNone;
            if (ps.object != 0) {
                if (const galactic::GalacticSim* g = galaxy()) {
                    const objects::ObjectHandle hnd = g->store().find(static_cast<objects::ObjectId>(ps.object));
                    if (hnd && g->store().alive(hnd)) t = g->store().type(hnd);
                }
            } else if (ps.type < data_.types.size()) {
                t = static_cast<objects::TypeIndex>(ps.type);
            }
            if (t != objects::kNone && t < data_.types.size()) {
                component = routed_.hover_component;
                object = ps.object != 0 ? ps.object : (kEncyTypeKey | static_cast<uint32_t>(t));
                type = t;
                price = ps.price;
            }
        }
    }
    ency_.update(component, object, now_s_);  // every frame: the countdown / fade run on the panel
    // Remember the hovered object's type so the pop-up of shown_object() still draws while it fades out; keep only the
    // shown and the hovered subjects.
    if (object != 0) {
        bool known = false;
        for (EncySubject& s : ency_types_)
            if (s.id == object) {
                s.type = type;
                s.price = price;
                known = true;
            }
        if (!known) ency_types_.push_back({object, type, price});
    }
    const uint32_t shown = ency_.shown_object();
    std::erase_if(ency_types_, [&](const EncySubject& s) { return s.id != shown && s.id != object; });
    if (shown == 0 || ency_.stage() == ui::EncyclopediaPanel::Stage::Hidden) return;
    const ui::HudLayout& layout = screen() == Screen::Battle ? ui_.tactical_hud.layout() : ui_.galactic_hud.layout();
    {  // #727 (0x9db00 [H]): the Droid Log and tech tree dialogs move the pop-up by Droid_Encyclopedia_Offset.
        const std::string page = info_.info_dialog();
        ency_.set_holocron_open(page == ui::dlg::kDroidLog || page.starts_with("IDD_TECH_TREE"));
    }
    const bool weather = screen() == Screen::Galactic && (shown & 0xF0000000u) == kEncyWeatherKey;
    if (screen() == Screen::Galactic && (shown & 0xF0000000u) == kEncyCorruptIconKey) {
        if (const std::optional<ui::EncyclopediaEntry> ce = corruption_icon_entry(shown & 0x0FFFFFFFu))
            if (ency_.build(dl, canvas, *ce, layout, ui_.faction_alt()).x > 0.0f) ++ency_shown_;
        return;
    }
    if ((shown & 0xF0000000u) == kEncyCorruptKey) {
        const size_t i = shown & 0x0FFFFFFFu;
        if (i < corrupt_tips_.size() && !corrupt_tips_[i].header.empty() &&
            ency_.build(dl, canvas, corrupt_tips_[i], layout, ui_.faction_alt()).x > 0.0f)
            ++ency_shown_;
        return;
    }
    if (std::optional<ui::EncyclopediaEntry> fleet = screen() == Screen::Galactic && !weather ? fleet_summary_entry(shown) : std::nullopt) {
        if (!summary || object != shown) return;  // a previous stack can still be in the encyclopedia's hold interval
        if (ency_.build(dl, canvas, *fleet, layout, ui_.faction_alt()).x > 0.0f) ++ency_shown_;
        return;
    }
    objects::TypeIndex shown_type = objects::kNone;
    int32_t shown_price = -1;
    for (const EncySubject& s : ency_types_)
        if (s.id == shown) {
            shown_type = s.type;
            shown_price = s.price;
        }
    if (shown_type == objects::kNone) return;
    const bool skirmish_battle = screen() == Screen::Battle && session_ && session_->spec().kind == SessionKind::Skirmish;  // mcx4 t14
    ui::EncyclopediaEntry e = weather ? weather_entry(data_, ui_.text, shown_type)
                                      : encyclopedia_entry(data_, ui_.text, ui_.hud_types, shown_type, skirmish_battle);
    // #1137: a build pad's pop-up shows the pad's price (the planet price, #1124), not Build_Cost_Credits.
    if (!weather && shown_price > 0) e.cost = ui::utf8_to_utf32(std::to_string(shown_price));
    // #1030 (0x2e2910 [H]): a planet's pop-up only once it is revealed (planet data +0x2c9), with its state.
    if (screen() == Screen::Galactic && !weather)
        if (const galactic::GalacticSim* g = galaxy())
            if (const PlanetIndex pi = planet_index(*g, shown); pi != kInvalidPlanet) {
                if (!g->planet_revealed_raw(pi)) return;
                planet_popup_state(*g, pi, e);
            }
    // HUD_GAPS §2.2: anchored at the hint bone of the HUD on screen (not the cursor).
    if (ency_.build(dl, canvas, e, layout, ui_.faction_alt()).x > 0.0f) ++ency_shown_;
}

const galactic::FleetState* App::find_fleet(uint32_t fleet_id) const {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return nullptr;
    const objects::ObjectStore& st = g->store();
    for (const galactic::FleetState& fl : g->fleets())
        if (fl.alive && st.alive(fl.object) && static_cast<uint32_t>(st.id(fl.object)) == fleet_id) return &fl;
    return nullptr;
}

bool App::own_fleet(uint32_t fleet_id) const {
    const galactic::FleetState* fl = find_fleet(fleet_id);
    return fl && fl->owner == local_player();
}

// #471 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md "t13" [H]): the summary pop-up of a hovered stack. `key` = a fleet's id
// (0x2efb40: the fleets of the stack, their members by type) or kEncyLandKey | a planet's id (0x2f25a0: the local player's
// surface units there; the port's hoverable land stack is the local player's own). The stack follows the HUD's: another
// player's fleets at a planet form one stack without the NumFleets visibility (app_hud.cpp), so the summary counts them
// all. Types are known for own and allied fleets, else with the planet's FleetContents visibility (i_button_unknown
// otherwise; the counts stay, as retail's "partial" marks only the icons [M]). nullopt = not a stack key / nothing to show.
std::optional<ui::EncyclopediaEntry> App::fleet_summary_entry(uint32_t key) const {
    const galactic::GalacticSim* g = galaxy();
    if (!g || key == 0) return std::nullopt;
    const objects::ObjectStore& st = g->store();
    const int32_t me = local_player();
    const bool land = (key & 0xF0000000u) == kEncyLandKey;
    const uint32_t id = key & ~kEncyLandKey;
    std::vector<objects::ObjectHandle> units;
    int32_t owner = -1;
    bool known = true, all_raid = false, all_stealth = false;
    if (land) {
        const PlanetIndex pi = planet_index(*g, id);
        if (pi == kInvalidPlanet || me < 0) return std::nullopt;
        owner = me;
        for (const objects::ObjectHandle h : g->planets()[pi].surface)
            if (st.alive(h) && st.owner(h) == owner) units.push_back(h);
    } else {
        const galactic::FleetState* fp = find_fleet(id);
        if (!fp) return std::nullopt;
        owner = fp->owner;
        using PI = galactic::GalacticSim::PlanetInfo;
        const bool at_planet = fp->planet != kInvalidPlanet && !fp->moving;
        units = game::fleet_preview_units(*g, me, *fp);
        known = owner == me || (me >= 0 && g->relation(me, owner) == galactic::Relation::Ally) ||
                (at_planet && g->can_see_planet_info(me, fp->planet, PI::FleetContents));
        const galactic::ConflictManager* cm = session_ && session_->battles() ? &session_->battles()->conflicts() : nullptr;
        all_raid = cm && cm->raid_force(owner, units);  // 0x432e20
        all_stealth = !units.empty() && std::all_of(units.begin(), units.end(), [g](objects::ObjectHandle h) { return g->hidden(h); });
    }
    if (units.empty() || owner < 0 || static_cast<size_t>(owner) >= g->players().size()) return std::nullopt;
    std::vector<objects::TypeIndex> types;
    std::vector<game::FleetTooltipGroup> groups;
    for (const objects::ObjectHandle h : units) {
        const objects::TypeIndex t = st.type(h);
        const auto at = std::find(types.begin(), types.end(), t);
        if (at != types.end()) {
            ++groups[static_cast<size_t>(at - types.begin())].count;
            continue;
        }
        types.push_back(t);
        game::FleetTooltipGroup gr;
        gr.count = 1;
        gr.pop = t < data_.types.size() ? data_.types.get_int(t, "Population_Value") : 0;
        gr.icon = t < ui_.hud_types.size() ? ui_.hud_types[t].icon_name : std::string();
        gr.known = known;
        gr.stealth = g->hidden(h);
        groups.push_back(std::move(gr));
    }
    const uint32_t f = g->players()[static_cast<size_t>(owner)].faction;
    const std::string_view faction = f < g->rules().factions.size() ? std::string_view(g->rules().factions[f].name) : std::string_view();
    const game::FleetTooltip s = game::fleet_tooltip_summary(faction, land, groups, all_raid, all_stealth);
    const auto text = [this](const std::string& k) {
        const std::u16string* t = ui_.text.find(k);
        return t ? ui::gui_unescape(ui::utf16_to_utf32(*t)) : ui::utf8_to_utf32(k);
    };
    ui::EncyclopediaEntry e;
    e.header = text(s.title);
    e.population = s.total;
    e.icon = "fleet_stacks_0" + std::to_string(ui::fleet_stack_layers(static_cast<uint32_t>(units.size()))) + ".tga";
    e.icon_tint = faction_rgba(*g, owner, false, ui::Rgba8{});
    for (const std::string& b : s.badges) e.badges += (e.badges.empty() ? U"" : U", ") + text(b);
    for (const game::FleetTooltipCell& c : s.cells) e.cells.push_back({c.icon, ui::utf8_to_utf32(c.label), c.stealth});
    return e;
}

// ui1 t01 (legacy docs/re/UI.md §3.1 gives the pointer set, not the rules; [port] legacy docs/PHASE4.md "UI1 cursor"): the object under the
// cursor (the order translator's world pick) sets the hover kind - own (SELECT), enemy of the local player (ATTACK),
// other owned objects friendly, unowned neutral - and, with a selection: can_attack = a selected unit can hit the
// target at all (combat can_hit is not NoTarget), in_range = one of those can hit it from where it stands or can move
// (a mobile unit walks into range), garrisonable = a selected unit may enter it (Can_Garrison), passable = the ground
// point under the cursor is passable for a selected land unit (any; space: always).
void App::fill_cursor_hover(ui::CursorContext& c) {
    using H = ui::CursorContext::Hover;
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    const sim::TacticalBattle* tb = battle();
    if (!tm || !tb) return;
    const uint32_t w = targets_.width, h = targets_.height;
    const ui::View v = ui::make_view(bview_.camera_params(w, h), w, h);
    const tactical::Ray ray = ui::pixel_ray(v, input_.mouse_x(), input_.mouse_y());
    tactical::QueryContext qc;
    const auto hit = ui::pick_world(tm->trees().all(), v, ray, tactical::kSkipDead, qc, world_pick_tests());
    const sim::LiveBattleReadView rv(*tb);  // #811
    const std::vector<uint32_t>& sel = session_ui_.orders.selection();
    if (!hit) {
        c.hover = H::Ground;
        if (!c.selection || bview_.space()) return;
        // The ground point: the ray against the terrain (fixed-point refine from z = 0, as the order translator does).
        const terrain::MapData* m = bview_.scene() ? &bview_.scene()->map() : nullptr;
        if (!m) return;
        float z = 0.0f;
        tactical::Vec3 p{};
        for (int i = 0; i < 4; ++i) {
            if (!ui::ray_plane_z(ray, z, p)) return;
            z = m->terrain.sample_height(p.x, p.y);
        }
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
        c.sellable = tb->sell_refund(tm->primary(), static_cast<uint8_t>(me), static_cast<objects::ObjectId>(hit->id)).has_value();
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
            if (u != hit->id && tb->can_garrison(static_cast<objects::ObjectId>(u), static_cast<objects::ObjectId>(hit->id))) {
                c.garrisonable = true;
                break;
            }
    }
}

void App::update_cursor(ui::HudDrawList& dl) {
    // ui ask 1: one cursor - the OS arrow is hidden over the window while the game draws its own.
    const bool locked_orbit = win_.cursor_locked() ||
                              (!paused_ && !ui_.gui.has_focus() && screen() == Screen::Battle && bview_.active() &&
                               bview_.camera().wants_cursor_lock());
    if (cinematic_hides_cursor() || locked_orbit) {  // cinematic mode or Tactical 360 orbit/roll lock hides both cursors
        set_os_cursor_hidden(true);
        return;
    }
    set_os_cursor_hidden(cursor_ok_ && !opt_.hidden);
    if (!cursor_ok_) return;
    ui::CursorContext c;
    c.movie = screen() == Screen::Movie;
    c.busy = screen() == Screen::SessionLoad;
    c.over_ui = routed_.hover_component >= 0 || ui_.gui.hit(input_.mouse_x(), input_.mouse_y());
    // #477 (0x2f5fee): POINTER_TACTICAL_SELL over the tactical_sell button.
    c.over_sell = screen() == Screen::Battle && routed_.hover_component >= 0 &&
                  routed_.hover_component == ui_.tactical_hud.sell_component();
    c.drag_selecting = input_.button(ui::Button::Left).dragging && screen() == Screen::Battle && !battle_router_.dragged();  // #1291
    c.selection = !session_ui_.orders.selection().empty();
    if (screen() == Screen::Galactic) {
        c.scrolling = gview_.camera().dragging();  // POINTER_MAP_SCROLLING_MODE while the map is dragged
        const ui::GalacticDrag& d = ui_.galactic_hud.drag();
        c.fleet_drag = d.active;
        c.drop_on_fleet = d.over_fleet;
        c.drop_on_planet = d.over_planet >= 0;
        c.drop_valid = d.valid;
        if (const uint32_t target = galactic_feed_.planet_id(d.over_planet); target && session_ && !session_->move_target_revealed(target))
            c.drop_valid = false;  // GRC 1.1: an unrevealed planet is no drop target
    } else if (screen() == Screen::Battle) {
        const auto drag = bview_.camera().drag();
        c.rotating = drag == ui::TacticalCameraController::Drag::Rotate || drag == ui::TacticalCameraController::Drag::Roll;
        c.scrolling = drag == ui::TacticalCameraController::Drag::Pan;
        // the hovered object decides the plain cursor (ATTACK / out of range / CANT_ATTACK, SELECT, GARRISON_IN,
        // MOVE / CANT_MOVE). [port] rules (legacy docs/PHASE4.md "UI1 cursor"): see fill_cursor_hover.
        bview_.set_hover(0);  // fill_cursor_hover sets the object under the cursor
        if (!c.over_ui && bview_.active()) fill_cursor_hover(c);
        // A running pick: the targeted-ability cursor (valid on a hit object / any ground point) or the landing-point one.
        if (!c.over_ui && bview_.active()) {
            const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
            const sim::TacticalBattle* tb = battle();
            const ui::TargetingController& targeting = session_ui_.battle.targeting.picks().ability();
            if (session_ui_.battle.targeting.picks().is(game::WorldPick::Ability) && tm && tb) {
                bool hit_friendly = false;
                if (targeting.target_kind() == ui::TargetKind::Object) {
                    const ui::View v = ui::make_view(bview_.camera_params(targets_.width, targets_.height), targets_.width, targets_.height);
                    tactical::QueryContext qc;
                    const auto hit = ui::pick_world(tm->trees().all(), v, ui::pixel_ray(v, input_.mouse_x(), input_.mouse_y()),
                                                    tactical::kSkipDead, qc, world_pick_tests());
                    c.target_valid = hit.has_value();  // no object under the cursor: the pick keeps waiting
                    hit_friendly = hit && !sim::LiveBattleReadView(*tb).is_enemy(local_player(), sim::LiveBattleReadView(*tb).combat_owner(static_cast<tactical::combat::ObjectId>(hit->id)));
                }
                c.targeting = ui::ability_pick_cursor(targeting.target_kind(), targeting.ability_type(), bview_.space(), hit_friendly);
            } else if (session_ui_.battle.targeting.picks().is(game::WorldPick::Reinforcement)) {
                c.targeting = ui::CursorContext::Targeting::Reinforcement;
            } else if (session_ui_.battle.targeting.picks().strike()) {
                // POINTER_BOMBING_RUN_TARGET (HUD_GAPS §9.5); #717 0x2f5c80 gives the bombardment pick the same cursor (0x21)
                c.targeting = ui::CursorContext::Targeting::BombingRun;
            } else if (session_ui_.battle.targeting.picks().is(game::WorldPick::SpecialWeapon)) {  // POINTER_ATTACK_WITH_SPECIAL_WEAPON_n / _INVALID
                c.targeting = ui::CursorContext::Targeting::SpecialWeapon;
                c.special_weapon = session_ui_.battle.targeting.picks().special_weapon_pointer();
                // #460 (0x491f80 / 0x386220 [H]): _INVALID unless the object under the cursor is a valid target.
                const auto hovered = static_cast<objects::ObjectId>(bview_.hover());
                c.target_valid = tm && tb && hovered != 0 && tb->sw_can_target(*tm, session_ui_.battle.targeting.picks().special_weapon(), hovered);
            }
        }
        // HUD_GAPS §1.4: the repair cursor over an own / allied damaged hard point not being repaired, when the selection
        // can repair hard points.
        if (!c.over_ui && c.selection && c.targeting == ui::CursorContext::Targeting::None && !session_ui_.battle.hud_hardpoints.empty() && bview_.active()) {
            const ui::View v = ui::make_view(bview_.camera_params(targets_.width, targets_.height), targets_.width, targets_.height);
            const int32_t r = ui::reticle_at(ui_.tactical_hud.canvas(), v, reticles_, session_ui_.battle.hud_hardpoints,
                                             static_cast<float>(input_.mouse_x()), static_cast<float>(input_.mouse_y()), now_s_);
            if (r >= 0) {
                const ui::HudHardPoint& hp = session_ui_.battle.hud_hardpoints[static_cast<size_t>(r)];
                if (!hp.enemy && hp.health < 1.0f && !hp.repairing && selection_can_repair())
                    c.targeting = ui::CursorContext::Targeting::Repair;
            }
        }
    }
    cursor_.update(ui::choose_pointer(c), now_s_);
    cursor_.build(dl, ui_.gui.canvas(), {static_cast<float>(input_.mouse_x()), static_cast<float>(input_.mouse_y())}, now_s_);
}

// Panels of the current screen into `lists` (one draw list per open panel; their shells follow open()).
void App::build_panels(std::vector<ui::HudDrawList>& lists) {
    const ui::Vec2f cur{static_cast<float>(input_.mouse_x()), static_cast<float>(input_.mouse_y())};
    auto frame_of = [&](ui::PanelFrame& f, bool open) {
        f.open = open;
        f.faction_alt = ui_.faction_alt();
        f.shells_loaded = panel_shells_ok_;
        f.time = now_s_;
        f.cursor_px = cur;
        f.dialog_has_focus = ui_.gui.has_focus();
    };
    // Hero roster (battle): the local player's named heroes on the map, and the types with Show_Hero_Head.
    std::vector<ui::HeroEntry> heroes;
    hero_types_.clear();
    if (screen() == Screen::Battle && bview_.active())
        for (const render::SnapshotObject& o : bview_.frame().objects)
            if (o.owner == local_player() && o.type < data_.types.size() && heroes.size() < 11 &&
                game::shows_hero_head(data_.types.get_bool(o.type, "Is_Named_Hero"),
                                      data_.types.get_bool(o.type, "Show_Hero_Head"))) {  // ledger: consumes GameObjectType.Show_Hero_Head
                ui::HeroEntry e;
                e.object = static_cast<uint32_t>(o.id);
                e.icon = type_icon(o.type);
                e.health = o.health_fraction;
                e.selected = std::binary_search(session_ui_.orders.selection().begin(), session_ui_.orders.selection().end(), static_cast<uint32_t>(o.id));
                // FIXPASS_GALACTIC §2.3: container = the hero's team container (AbilitySystem team membership); none ->
                // kNoObject (a double click then selects every object of the hero's type).
                e.container = commands::kNoObject;
                if (const sim::TacticalBattle* b = battle())
                    if (const tactical::combat::ObjectId c = sim::LiveBattleReadView(*b).container_of(static_cast<tactical::combat::ObjectId>(o.id));
                        c != tactical::combat::kNoObject)
                        e.container = static_cast<uint32_t>(c);
                e.tooltip = type_label(data_, ui_.text, o.type);
                hero_types_.emplace_back(e.object, o.type);
                heroes.push_back(e);
            }
    // HUD_GAPS §3.2: the galactic roster (good set) every frame - the local player's named heroes on the map, then the
    // ones being built / awaiting respawn, max 11.
    if (screen() == Screen::Galactic)
        if (const galactic::GalacticSim* gs = galaxy()) {
            const std::vector<uint32_t> sel = session_ui_.orders.selection();
            galactic_heroes_ = galactic_hero_entries(
                *gs, local_player(),
                [this](uint32_t t) { return type_icon(t); }, sel, 11,
                [this](uint32_t t) { return galactic_feed_.type_ranking(t); });
            for (ui::HeroEntry& e : galactic_heroes_)
                if (const objects::TypeIndex t = data_.types.resolve_name(e.type_name); t != objects::kNone) {
                    e.tooltip = type_label(data_, ui_.text, t);
                    if (e.object != 0 && e.object != commands::kNoObject) hero_types_.emplace_back(e.object, t);
                }
            heroes = galactic_heroes_;
        }
    ui::HeroPanelFrame hf;
    frame_of(hf, !heroes.empty());
    // FIXPASS_GALACTIC §2.1: the good bar is the local player's own (self / allied heroes), whatever the faction.
    hf.good = true;
    hf.tactical = screen() == Screen::Battle;
    hf.heroes = heroes;
    hero_panel_.build(hf);
    const bool galactic = screen() == Screen::Galactic;
    // P4 host: the open special dialog (GameSession::special_dialog, else the smoke's preview) feeds its panel from the
    // GalacticSim getters (game_info.cpp special_panel).
    const uint32_t kind = panel_kind();
    const SpecialDialog* dlg = session_ ? session_->special_dialog() : nullptr;
    const galactic::GalacticSim* g = galaxy();
    PlanetIndex pi = kInvalidPlanet;
    uint32_t planet_id = commands::kNoObject, hero_id = 0;
    if (g && kind) {
        planet_id = dlg ? dlg->planet_id : preview_planet_;
        hero_id = dlg ? dlg->hero_id : 0;
        pi = dlg ? dlg->planet : planet_index(*g, preview_planet_);
    }
    // #71 t08 / t01: the Neutralize_Hero and slice picks are GUI dialogs (IDD_NEUTRALIZE_HERO_DIALOG, IDD_SLICE_DIALOG), not
    // HUD panels. Each is open while the session's dialog of its kind is; a new one (another frame) is shown afresh, and the
    // rows' prices and pickable state follow the credits every frame. Their answers are ScreenAction NeutralizeHero / Slice
    // and the *Cancelled kinds.
    const auto sync = [&](uint32_t which, bool open, auto rows, auto show, auto set, auto close) {
        if (galactic && dlg && g && dlg->kind == which) {
            if (open && special_shown_ != dlg->frame) {
                (info_.*close)();
                open = false;
            }
            if (!open) {
                (info_.*show)(rows());
                special_shown_ = dlg->frame;
            } else {
                (info_.*set)(rows());
            }
        } else if (open) {
            (info_.*close)();
        }
    };
    sync(galactic::kSpecialNeutralize, info_.neutralize_open(),
         [&] { return neutralize_dialog_rows(data_, ui_.text, session_->neutralize_rows(), g->credits(local_player())); },
         &ui::InfoScreens::show_neutralize, &ui::InfoScreens::set_neutralize, &ui::InfoScreens::close_neutralize);
    sync(galactic::kSpecialSlice, info_.slice_open(),
         [&] { return slice_dialog_rows(*g, data_, ui_.text, local_player(), dlg->planet, dlg->hero_id); }, &ui::InfoScreens::show_slice,
         &ui::InfoScreens::set_slice, &ui::InfoScreens::close_slice);
    SpecialPanelData pd;
    if (g && pi != kInvalidPlanet) pd = special_panel(*g, data_, ui_.text, ui_.hud_types, local_player(), kind, pi, hero_id);
    const bool show = galactic && pi != kInvalidPlanet;
    ui::BlackMarketFrame mf;
    frame_of(mf, show && kind == galactic::kSpecialBlackMarket);
    mf.planet = planet_id;
    mf.title = pd.title;
    mf.subtitle = pd.subtitle;
    mf.tech_label = pd.market_tech;
    mf.slots_label = pd.market_slots;
    mf.purchased_label = pd.market_purchased;
    mf.items = pd.market;
    market_.build(mf);
    ui::SabotageFrame sf;
    frame_of(sf, show && kind == galactic::kSpecialSabotage);
    sf.planet = planet_id;
    sf.subtitle = pd.sabotage_building;  // #318: bm_title stays empty
    sf.steal_text = pd.sabotage_description;
    sf.targets = pd.sabotage;
    sabotage_.build(sf);
    ui::CorruptionFrame cf;
    frame_of(cf, show && kind == galactic::kSpecialCorruption);
    cf.planet = planet_id;
    cf.planet_title = pd.title;        // #318 (0x1403c6eb0 [H]): TEXT_CORRUPTION_TITLE, then the planet's name
    cf.planet_subtitle = pd.subtitle;  // the defiler lines stay empty in choice mode
    cf.requirement_label = pd.corruption_requirement;
    cf.options = pd.corruption;  // P4 host: requirement n/m rows, enabled by corruption_requirements (all four checks)
    corrupt_tips_.clear();
    for (const ui::CorruptionOption& o : pd.corruption) corrupt_tips_.push_back(o.tooltip);
    corruption_.build(cf);
    ui::HackFrame kf;
    frame_of(kf, show && kind == galactic::kSpecialHack);
    kf.planet = planet_id;
    kf.target = pd.hack_target;
    kf.title = pd.title;
    kf.cost = pd.hack_cost;
    kf.lines = pd.hack_lines;
    kf.enabled = pd.hack_enabled;
    hack_.build(kf);
    // Panels may share a shell (market / slice): hide every panel shell, then show the open panels' active ones.
    for (ui::HudPanel* p : panels())
        for (const int32_t s : p->shells())
            if (s >= 0) panel_shells_.set_visible(static_cast<uint32_t>(s), false);
    for (ui::HudPanel* p : panels()) {
        if (const int32_t s = p->active_shell(); s >= 0) panel_shells_.set_visible(static_cast<uint32_t>(s), true);
        if (p->open()) lists.push_back(p->draw_list());
    }
}

}  // namespace alamo_game_app
