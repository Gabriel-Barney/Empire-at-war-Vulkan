// alamo_game App: screens, panels, saves, battle prompts, holocron / encyclopedia, cursor (split from game_main.cpp).
#include "game_app.hpp"
#include "alamo/game/live_session_host.hpp"
#include "present_latency.hpp"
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
    if (!force && frames_ - display_.refresh_checked_frame < 120) return;
    display_.refresh_checked_frame = frames_;
    const uint32_t hz = monitor_refresh_hz(win_.native_handle());
    if (hz != display_.refresh_hz) std::printf("display: %u Hz\n", hz);
    display_.refresh_hz = hz;
    const int32_t cap = opt_.frame_cap == ui::kFrameCapDisplay ? static_cast<int32_t>(display_.refresh_hz) : opt_.frame_cap;
    // BM2a: a real-time benchmark run uses its preset's cap (the fixed-frames mode never caps).
    const bool capped = live_input() || (bench_active() && !bench_fixed());
    display_.limiter.set_fps(capped && cap > 0 ? static_cast<uint32_t>(cap) : 0u);
}

// A new swap mode takes effect on a swapchain recreate (same size).
void App::set_present_mode(rhi::PresentMode m) {
    if (m == opt_.mode) return;
    opt_.mode = m;
    sc_.set_present_mode(m);
    gpu_.ring.wait_idle();
    if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency)) plt->pause_for_swapchain_change();
    sc_.recreate(win_.width(), win_.height());
    const VkPresentModeKHR pm = sc_.present_mode();
    std::printf("video: present mode %s\n", pm == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : pm == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "fifo");
}

void App::apply_display(const DisplayMode& m, std::wstring_view preferred_device) {
    std::string line;
    apply_display_mode(win_.native_handle(), m, &line, display_.window_mode, preferred_device);
    display_.applied_mode = m;
    std::printf("video: %s\n", line.c_str());
    sync_exclusive_fullscreen();
}

void App::sync_exclusive_fullscreen() {
    const bool want = display_.window_mode == ui::WindowMode::Fullscreen;
    sc_.set_exclusive_fullscreen(want);
    if (want == sc_.exclusive() || win_.minimized()) return;  // a minimized window gets it on its restore's recreate
    gpu_.ring.wait_idle();
    if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency)) plt->pause_for_swapchain_change();
    sc_.recreate(win_.width(), win_.height());
    if (want) std::printf("video: exclusive full screen %s\n", sc_.exclusive() ? "on" : ctx_.caps().full_screen_exclusive ? "refused" : "not offered by the driver");
}

void App::on_focus_lost() {
    win_.set_cursor_locked(false);
    controls_.router.reset();
    // Focus loss synthesizes button releases. Never turn one into a reserve drop.
    if (session_ui_.battle.targeting.picks().is(game::WorldPick::Reinforcement)) cancel_picks();
    cine().lose_focus();
    if (bview_.active()) bview_.camera().clear_transient_state();
}

void App::on_activation_changed() {
    if (!win_.app_active()) on_focus_lost();
    if (display_.window_mode != ui::WindowMode::Fullscreen || !live_input()) return;
    if (!win_.app_active()) {
        display_.restore_device = display_device_name(win_.native_handle());
        minimize_window(win_.native_handle());
        restore_display_mode();
        std::printf("video: full screen left (another application is active)\n");
    } else if (display_.applied_mode.width && display_.applied_mode.height) {
        restore_window(win_.native_handle());
        apply_display(display_.applied_mode, display_.restore_device);
        display_.restore_device.clear();
        update_display_rate(true);
    }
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
        return pub ? render::snapshot_alpha(pub->timing, static_cast<uint64_t>(profile::now_ns())) : 1.0f;
    }
    // BM2a: a real-time benchmark interpolates like live play.
    const bool dedicated = !session_ && game::live_session_host_ptr(session_ui_.live_sim) != nullptr;
    if ((!live_input() && !bench_active()) || (!session_ && !bview_.active() && !dedicated)) return 1.0f;
    const auto interpolate = [this](uint32_t p) {
        if (demo_session() && !bench_active()) return driver_.demo.interpolation(now_s_, p);
        if (last_tick_ms_ == prev_tick_ms_) return 1.0f;
        const uint32_t period = std::clamp(last_tick_ms_ - prev_tick_ms_, p, 2u * p);
        return render::tick_alpha(static_cast<uint32_t>(ms_since(t0_)), last_tick_ms_, period);
    };
    if (bview_.active()) {
        const auto pub = bview_.latest_publication();
        // #2065: a dedicated battle's ticks complete on the owner thread: interpolate from their published times, as the
        // threaded benchmark (the main thread's last_tick_ms_ never sees them)
        if (dedicated) return pub ? render::snapshot_alpha(pub->timing, static_cast<uint64_t>(profile::now_ns())) : 1.0f;
        if (pub && pub->timing.period_ms > 0) return interpolate(pub->timing.period_ms);
    }
    if (dedicated) {
        // #2065: the dedicated galaxy: step_dedicated_live_session stamps last_tick_ms_ / prev_tick_ms_ as it drains the
        // owner's ticks (one per campaign Begin, so the gap is the effective period, fast mode and game speed included)
        const uint32_t gap = last_tick_ms_ - prev_tick_ms_;
        return gap == 0 ? 1.0f : interpolate(std::clamp(gap, 8u, 200u));
    }
    if (!session_) return 1.0f;
    const uint32_t pace = session_->host().pacing().period_ms();
    return interpolate(pace);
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
    auto& purchase = info_ui_.purchase;
    purchase = SkirmishPurchase{spec};
    purchase.list.credits = opt_.smoke == "skirmish" ? 20000 : 10000;  // [smoke] room for a fleet larger than the space unit cap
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
        purchase.list.units.push_back(std::move(e));
    }
    std::printf("skirmish buy list: %zu rows (%s, %s)%s\n", purchase.list.units.size(), spec.skirmish.human_faction.c_str(), land ? "land" : "space",
                bo.multiplayer_list_only ? " [mod: Tactical_Buildable_Objects_Multiplayer types only]" : "");
    if (!info_ui_.dialogs.show_buy_units(purchase.list)) {  // no dialog in the script: start with the defaults
        if (!start_session(spec)) open_main_menu();
    }
}

void App::handle_screen_actions(const std::vector<ui::ScreenAction>& acts) {
    auto& purchase = info_ui_.purchase;
    using K = ui::ScreenAction::Kind;
    for (const ui::ScreenAction& a : acts) {
        switch (a.kind) {
            case K::BuyUnit:
            case K::SellUnit:
                for (ui::BuyUnitEntry& u : purchase.list.units)
                    if (u.type == a.map) {
                        if (a.kind == K::BuyUnit && game::skirmish_buy_allowed(data_.rules, data_.types, u.type_index, u.owned, purchase.list.credits)) {
                            purchase.list.credits -= u.cost;
                            ++u.owned;
                            ++purchase.bought[u.type];
                        } else if (a.kind == K::SellUnit && u.owned > 0) {
                            purchase.list.credits += u.cost;
                            --u.owned;
                            if (--purchase.bought[u.type] == 0) purchase.bought.erase(u.type);
                        }
                    }
                for (ui::BuyUnitEntry& u : purchase.list.units) u.can_buy = game::skirmish_buy_allowed(data_.rules, data_.types, u.type_index, u.owned, purchase.list.credits);
                info_ui_.dialogs.set_buy_units(purchase.list);
                break;
            case K::SellAllUnits:
                for (ui::BuyUnitEntry& u : purchase.list.units) {
                    purchase.list.credits += static_cast<int64_t>(u.cost) * u.owned;
                    u.owned = 0;
                    u.can_buy = true;
                }
                purchase.bought.clear();
                info_ui_.dialogs.set_buy_units(purchase.list);
                break;
            case K::BuyUnitsDone: {
                SessionSpec s = purchase.spec;
                std::vector<std::string> units;
                for (const auto& [type, n] : purchase.bought)
                    for (uint32_t k = 0; k < n; ++k) units.push_back(type);
                const bool land = skirmish_map_is_land(s.skirmish_map);
                if (!units.empty()) (land ? s.skirmish.ground_human : s.skirmish.units_human) = units;
                if (!start_session(s)) {
                    control().notes.push_back("skirmish on " + s.skirmish_map + " did not start");
                    open_main_menu();
                }
                break;
            }
            case K::BuyUnitsBack: open_main_menu(); break;
            // #71 t08: SpecialAbility kind 3. [port] a pick GameSession refuses (the row stopped being pickable) closes the
            // panel and sends nothing; retail sends it and its executor plays the error sound (GALAB §7.6).
            case K::NeutralizeHero:
                if (a.button < 0 || !admitted(submit_galactic_special(game::GalacticSpecialAction::neutralize(static_cast<size_t>(a.button)))))
                    close_special_dialog();  // #2033: dedicated play through the CloseSpecialDialog control
                break;
            case K::NeutralizeHeroCancelled:
            case K::SliceCancelled:
                close_special_dialog();
                break;
            // #71 t01: SpecialAbility kind 2 (REMAINING_GAPS 1.3.1); [port] a refused pick closes the panel. (The smoke's
            // black-market preview never opens this dialog, so no preview check here.)
            case K::Slice:
                session_ui_.story_ui.generic("slice");
                session_ui_.story_ui.generic("slice_slot");  // 0x3e4450: the slot-bar form of the pick [M]  // STY1 t03 (0xf5d10 / 0x3e4450): the option was picked
                if (a.button < 0 || !admitted(submit_galactic_special(game::GalacticSpecialAction::slice(static_cast<uint32_t>(a.button)))))
                    close_special_dialog();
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
                info_ui_.screens.show_message(m);
                break;
            }
            case K::BattleEndContinue:
                session_ui_.story_ui.generic("battle_end_closed");  // L1/S4 wave 1: legacy docs/re/STORY.md 4.1 step 6, GENERIC "battle_end_closed"
                if (session_ui_.transition.continue_game()) audio_.galactic_resume();  // the win / lose music ends with the screen
                if (auto* live = game::live_session_host_ptr(session_ui_.live_sim); live && !session_ && live->campaign_poll()) {
                    (void)live->resume_galaxy_after_battle_end();
                } else if (session_ && session_->spec().kind == SessionKind::Skirmish) {
                    session_ui_.transition.skirmish_ended = true;
                    flow_.on(ScreenEvent::MainMenu);
                    if (opt_.smoke.empty()) session_.reset();  // smoke runs keep it for the CRC check
                    open_main_menu();
                } else if (live && !session_) {  // #2044: a dedicated skirmish's summary closed
                    session_ui_.transition.skirmish_ended = true;
                    end_session();
                    flow_.on(ScreenEvent::MainMenu);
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
                    const std::string path = std::exchange(menu_.saves.different_data, std::string());
                    if (a.button == 0 && !path.empty() && load_save_file(path, nullptr, true))
                        screen_line(port_text(U"Loaded with different data: continuing it is not supported"), ui::Rgba8{255, 200, 64, 255});
                } else if (a.tag == "battle_choice") {  // [port] a scripted message-box prompt: button 1 = Auto-Resolve
                    answer_battle_prompt(a.button == 1);
                } else if (a.tag == "retry") {  // Lua Activate_Retry_Dialog: Retry restarts the session, Quit leaves it
                    if (a.button == 0 && active_spec()) {  // #2041: dedicated play too
                        // Retry loads [AutoSave] (0x55b60); without one (no battle began yet) it restarts the session
                        const SessionSpec spec = *active_spec();
                        if (!menu_.saves.directory.empty() && save_exists(menu_.saves.directory, kAutoSaveName) && load_saved_game(kAutoSaveName)) break;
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
                session_ui_.summary_completed = a.button == 1;
                session_ui_.summary_entry = 0;    // the tab's first row
                open_story_summary();  // refill
                break;
            // P4 host: the answer goes through the command stream; its result comes at the command phase
            // (GameSession::port_event). The story summary's Abandon is permanently disabled (P4_SIM_SYSTEMS §9.1).
            case K::AutoResolve:  // the retreat dialog's Autoresolve (tactical)
                if (session_) (void)session_->auto_resolve_battle();
                else if (game::live_session_host_ptr(session_ui_.live_sim)) (void)submit(game::tactical_auto_resolve_event());  // #2041
                std::printf("battle: auto-resolve requested\n");
                break;
            default: break;  // retreat (its command was sent), planet info / story / holocron closes: nothing to do
        }
    }
}

void App::show_battle_end(bool dialog) {
    show_battle_end(session_ ? game::capture_battle_end_facts(*session_, local_player()) : game::BattleEndFacts{}, dialog);
}

void App::show_battle_end(const game::BattleEndFacts& end, bool dialog) {
    ui::BattleEndInfo info;
    // ui3 t05 (GALACTIC_DIALOGS §3.1, the same IDD_BATTLE_END_DIALOG as after an auto-resolve): the winner is the ended
    // battle's result (CampaignBattles::last_battle_end, after an auto-resolve from tactical too), not a log string.
    const int32_t me = local_player();
    if (end.valid) info.victory = end.winner == me;
    info.title = info.victory ? txt("TEXT_WIN_BATTLE", U"You have won the battle!") : txt("TEXT_LOST_BATTLE", U"You have lost the battle!");
    // L1/S4 wave 1 (legacy docs/re/SCRIPT_GAPS.md 4.2): the local player lost a battle that ran a tactical plot set -> STORY_MISSION_LOST
    // to the galactic story, name = that plots file (the shipped Param1 values) [inferred: the original's "monitor
    // MISSION_LOST name" source is not specified].
    if (!info.victory && !session_ui_.battle_plots.empty()) session_ui_.story_ui.mission_lost(session_ui_.battle_plots);
    session_ui_.battle_plots.clear();
    info.planet = session_ui_.transition.place;  // QA U1: the localized place, never the log's map file name
    // Playtest QA D1 / V1: the ended battle's own records (the old per-frame map also kept the attract demo's losses and
    // missed the final tick's deaths).
    const std::vector<game::BattleLossRecord>& dead = end.losses;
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
        if (std::find(end.named_hero_types.begin(), end.named_hero_types.end(), d.type) != end.named_hero_types.end()) {
            std::vector<std::string>& heroes = d.owner == me ? info.your_heroes : info.enemy_heroes;
            const std::string icon = type_icon(d.type);
            if (!icon.empty() && heroes.size() < 5 && std::find(heroes.begin(), heroes.end(), icon) == heroes.end()) heroes.push_back(icon);
        }
        if (r.cost > 0) ++lost[d.owner][d.type];
    }
    add_loss_rows(info, lost, me);
    const game::ArSummary sum = game::summarize_auto_resolve(records, me);
    info.battle_seconds = end.valid ? static_cast<int64_t>(end.frames / 30u) : -1;
    info.bounty = game::battle_end_bounty_shown(end.local_bounty, end.local_benefits_from_corruption);
    info.your_loss_value = sum.loss_value[0];
    info.enemy_loss_value = sum.loss_value[1];
    info.your_efficiency = sum.efficiency[0];
    info.enemy_efficiency = sum.efficiency[1];
    info.can_save_replay = false;  // N1
    info.return_to_galactic = active_spec() && active_spec()->kind == SessionKind::Campaign;  // #1491: a skirmish exits
    if (!dialog) return;  // a linked battle's skip - the story and score bookkeeping above, no screen, no music
    // the dialog's music call (modes 9 / 10; no change when the declare already set that mode).
    audio_.battle_end(info.victory, end.music_faction);
    session_ui_.transition.summary(info_ui_.screens.show_battle_end(info), false);
}

// GALACTIC_DIALOGS §3.1 step 2: IDD_BATTLE_END_DIALOG after the local player's auto-resolve (pauses: ticks wait for
// Continue). Title TEXT_WIN_BATTLE / TEXT_LOST_BATTLE, the planet, the battle time, salvage (TEXT_SUMMARY_BOUNTY_COLLECTED),
// both sides' lost units by type (the forces recorded at the choice that are gone now; types costing 0 skipped) with their
// credit values, the lost named heroes' icons (5 per side) and the combat efficiency. #1150: the time is 00:00:00,
// the salvage the conflict log's bounty for you, the efficiency from game::summarize_auto_resolve (battle_summary.hpp).
void App::show_auto_resolve_end(const galactic::ConflictLogEntry& e) {
    const auto panels = galactic_panels();
    if (!panels) return;
    const int32_t me = local_player();
    ui::BattleEndInfo info;
    info.victory = e.winner == me;
    info.title = info.victory ? txt("TEXT_WIN_BATTLE", U"You have won the battle!") : txt("TEXT_LOST_BATTLE", U"You have lost the battle!");
    info.planet = planet_label(data_, ui_.text, *panels, e.planet);
    std::vector<game::ArUnitRecord> records;
    records.reserve(session_ui_.transition.auto_units.size());
    game::BattleLosses lost;
    for (const BattleTransition::AutoUnit& u : session_ui_.transition.auto_units) {
        const uint32_t t = static_cast<uint32_t>(u.type);
        const bool gone = u.id == 0 || panels->find_object_type(u.id) == galactic::kNoIndex;
        game::ArUnitRecord r;
        r.owner = u.owner;
        r.destroyed = gone;
        r.cost = t < data_.rules.types.size() ? static_cast<int64_t>(data_.rules.types[t].build_cost) : 0;
        r.power = t < data_.rules.types.size() ? data_.rules.types[t].ai_combat_power : 0.0f;
        records.push_back(r);
        if (!gone) continue;
        if (t < data_.rules.types.size() && (data_.rules.types[t].named_hero || data_.rules.special.type(t).named_hero)) {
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
    info.bounty = game::battle_end_bounty_shown(collected, panels->diplomacy.benefits_from_corruption(me));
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
    if (const auto* pe = panels->diplomacy.find_player(info.victory ? e.loser : e.winner)) winner = pe->faction_name;
    audio_.battle_end(info.victory, winner);
    session_ui_.transition.summary(info_ui_.screens.show_battle_end(info), true);
    if (session_ui_.transition.end_open()) ++totals_.auto_results;
    const bool attacker = e.attacker == me;
    const auto* pe = panels->planets.at(e.planet);
    std::printf("auto-resolve end: %s at %s, time 00:00:00, salvage %lld, units lost yours %u ($%lld) / enemy %u ($%lld), "
                "efficiency %d%% / %d%%, heroes lost %zu / %zu (sim combatants yours %u / enemy %u)\n",
                info.victory ? "victory" : "defeat", pe ? pe->row_name.c_str() : "",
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
    if (const auto panels = galactic_panels()) {
        if (const auto* pe = panels->diplomacy.find_player(player)) {
            if (const std::u16string* s = pe->faction_text_id.empty() ? nullptr : ui_.text.find(pe->faction_text_id))
                return ui::utf16_to_utf32(*s);
            return ui::utf8_to_utf32(pe->faction_name);
        }
        return {};
    }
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
    info_ui_.screens.show_message(m);
}

// [port-text: retail's English for TEXT_SAVE_FAILED, its stand-in (the key is on the lines that use it)]

void App::save_game_as(const std::string& typed) {
    if (typed == kAutoSaveName) return;  // retail rejects the reserved name (the box is cleared, nothing saved)
    if (save_game_dedicated(typed)) return;  // #2041
    // [port-text: the detail lines go through port_text inside save_message]
    if (!session_ || demo_session()) return save_message(port_text(kCannotSave), "no game is running");
    // [port-text: the detail lines go through port_text inside save_message]
    if (menu_.saves.directory.empty()) return save_message(txt("TEXT_SAVE_FAILED", kSaveFailed), "no saved games folder");
    std::string path, err;
    if (!save_game(*session_, menu_.saves.directory, typed, session_title(), unix_now(), &path, &err)) {
        const bool refused = !session_->check_save().empty();  // cached: no second save
        save_message(refused ? port_text(kCannotSave) : txt("TEXT_SAVE_FAILED", kSaveFailed), err);
    } else {
        ++menu_.saves.written;
        std::printf("saves: saved %s at tick %" PRIu64 "\n", path.c_str(), session_->host().frame());
        screen_line(txt("TEXT_SAVED_OK", U"Game Saved"), ui::Rgba8{255, 255, 255, 255});
    }
    ui_.front.refresh_saves();
}

// Load from the main menu or the in-game menu: the save is rebuilt and loaded into a new session first; only when that
// worked does it replace the running session (a failed load leaves the current game / menu as it was).
bool App::load_saved_game(const std::string& name) { return load_save_file(save_path(menu_.saves.directory, name)); }

bool App::load_save_file(const std::string& path, const commands::CommandRecording* replay, bool allow_different_data) {
    if (!replay)
        if (const auto dedicated = load_save_dedicated(path, allow_different_data)) return *dedicated;  // #2041
    std::string err;
    bool different_data = false;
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
    return enter_session(std::move(s), path, replay);
}

// mcx3 t05 (D3): the save is this game's but its data (a mod's version) differs: offer Load anyway, and say that
// continuing an outdated save on a newer mod version is not supported.
void App::show_different_data_load(const std::string& path, const std::string& err) {
    std::printf("saves: %s: data differs: %s\n", path.c_str(), err.c_str());
    menu_.saves.different_data = path;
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
    info_ui_.screens.show_message(m);
}

void App::delete_saved_game(const std::string& name) {
    std::string err;
    if (!delete_save(menu_.saves.directory, name, &err)) save_message(port_text(U"The saved game could not be deleted"), err);
    else std::printf("saves: deleted %s\n", name.c_str());
    ui_.front.refresh_saves();
}

// #1615: report local losses and keep the player's requested battle results. A conquest is reported
// separately by the story's owner-change listener, including after an AI battle.
void App::auto_resolve_result(const render::GalacticPanelSnapshot& panels, const galactic::ConflictLogEntry& e) {
    const int32_t me = local_player();
    const bool involved = e.attacker == me || e.defender == me;
    const bool chosen = session_ui_.transition.auto_result(e.planet, involved);
    if (!involved) return;
    const bool view_attacker = me == e.attacker;
    const uint32_t n_own = view_attacker ? e.attacker_losses : e.defender_losses;
    const uint32_t n_other = view_attacker ? e.defender_losses : e.attacker_losses;
    const bool land = e.kind == galactic::ConflictKind::Land;
    const bool win = e.winner == me;
    const std::u32string planet = planet_label(data_, ui_.text, panels, e.planet);
    screen_line(ui::auto_resolve_text(&ui_.text, !land, win, ar_result_magnitude(win, n_own, n_other), faction_label(me), planet, n_own),
                ui::kAutoResolveTextColor);
    if (chosen)
        for (const BattleTransition::AutoUnit& u : session_ui_.transition.auto_units) {
            const uint32_t t = static_cast<uint32_t>(u.type);
            const bool gone = u.id == 0 || panels.find_object_type(u.id) == galactic::kNoIndex;
            const bool hero = t < data_.rules.types.size() && (data_.rules.types[t].named_hero || data_.rules.special.type(t).named_hero);
            if (gone && hero)
                screen_line(ui::auto_resolve_hero_loss_text(&ui_.text, type_label(data_, ui_.text, u.type), planet), ui::kAutoResolveTextColor);
        }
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
        const auto ack = submit_galactic_special(game::GalacticSpecialAction::begin_linked());
        std::printf("battle choice: begin (story link%s)\n", admitted(ack) ? "" : ", not sent");
        return;
    }
    const bool ar = choice == BattleTransition::Choice::AutoResolve;
    const galactic::BattleChoice c = ar ? galactic::BattleChoice::AutoResolve : galactic::BattleChoice::Fight;
    const auto panels = galactic_panels();
    const auto* prompt = panels && panels->advisor.prompt.pending ? &panels->advisor.prompt : nullptr;
    const bool sent = admitted(submit_galactic_special(game::GalacticSpecialAction::choose_battle(c)));
    // #1250: the camera dollies to the planet first (the sim held), then the load screen (QA t11) opens
    if (sent && !ar && prompt) session_ui_.transition.fight(*this, *this, prompt->planet, !prompt->land);
    if (sent && ar && prompt) {
        ++totals_.auto_resolves;
        session_ui_.transition.auto_started(prompt->planet);
        const galactic::GalacticSim* g = galaxy();
        const galactic::ConflictInfo* head = session_ ? session_->conflict_head() : nullptr;
        if (g && head) {
            for (const int32_t side : {head->attacker, head->defender})
                for (const objects::ObjectHandle m : conflict_units(*g, *head, side))
                    session_ui_.transition.auto_units.push_back({side, g->store().type(m), m, static_cast<uint32_t>(g->store().id(m))});
        }
    }
    std::printf("battle choice: %s\n", ar ? "auto-resolve" : "begin");
}

void App::open_battle_prompt(const render::GalacticPanelSnapshot& panels,
                             const render::GalacticAdvisorPromptSnap::ConflictPromptSnap& c) {
    session_ui_.transition.prompt = {};
    session_ui_.transition.prompt.planet = c.planet;
    session_ui_.transition.prompt.land = c.land;
    session_ui_.transition.prompt.story_pending = c.story_locked;
    auto copy_side = [](const render::GalacticAdvisorPromptSnap::BattleForceSnap& s) {
        BattleForceSummary out;
        out.icon = s.icon;
        out.hero = s.hero;
        out.units = s.units;
        out.stacks = s.stacks;
        apply_commander_icon(out, s.faction_commander_icon);
        return out;
    };
    session_ui_.transition.prompt.left = copy_side(c.left);
    session_ui_.transition.prompt.right = copy_side(c.right);
    session_ui_.transition.prompt.planet_name = planet_label(data_, ui_.text, panels, c.planet);
    session_ui_.transition.prompt.title = session_ui_.transition.prompt.planet_name +
                    (session_ui_.transition.prompt.land ? txt("TEXT_TACTICAL_LAND_BATTLE_IS_PENDING", U": PLANETARY BATTLE IMMINENT!")
                                  : txt("TEXT_TACTICAL_SPACE_BATTLE_IS_PENDING", U": SPACE BATTLE IMMINENT!"));
    // #472 (game::battle_prompt_rule): the advanced options' auto-resolve option.
    const data::GameConstants& gc = data_.db.constants();
    const SessionSpec* spec = active_spec();  // #2039: dedicated play has no inline session
    if (!spec) return;
    const BattlePromptRule rule = battle_prompt_rule(
        session_ui_.transition.prompt.story_pending, spec->game_options, spec->auto_resolve_option,
        static_cast<float>(gc.get_int("AutoResolveVoteDefaultTimeOut", 15)), gc.get_bool("AutoResolveVoteDefaultToTactical", false));
    // #999: SFXEvent_Land_Invasion_Commencing plays at the Land_Invade itself (galactic_announcement LandInvade), not here.
    if (!rule.auto_now) audio_.battle_pending(session_ui_.transition.prompt.land);  // "always" answers at once: no pending SFX for a prompt that never shows
    session_ui_.transition.open_prompt();  // the banner (GalacticHudFrame::battle) until Begin / Auto-Resolve
    ++totals_.choices;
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
void App::open_linked_banner(const render::GalacticPanelSnapshot& panels,
                             const render::GalacticAdvisorPromptSnap::ConflictPromptSnap& r) {
    session_ui_.transition.prompt = {};
    session_ui_.transition.prompt.planet = r.planet;
    session_ui_.transition.prompt.land = r.land;
    session_ui_.transition.prompt.story_pending = true;
    session_ui_.transition.prompt.linked = true;
    session_ui_.transition.prompt.planet_name = planet_label(data_, ui_.text, panels, r.planet);
    session_ui_.transition.prompt.title = session_ui_.transition.prompt.planet_name + (session_ui_.transition.prompt.land ? txt("TEXT_TACTICAL_LAND_BATTLE_IS_PENDING", U": PLANETARY BATTLE IMMINENT!")
                                                        : txt("TEXT_TACTICAL_SPACE_BATTLE_IS_PENDING", U": SPACE BATTLE IMMINENT!"));
    audio_.battle_pending(session_ui_.transition.prompt.land);
    session_ui_.transition.open_prompt();
    ++totals_.choices;
    std::printf("battle prompt: %s (%s, story link, begin only, map %s)\n", utf8_of(session_ui_.transition.prompt.title).c_str(), session_ui_.transition.prompt.land ? "land" : "space",
                r.linked_map.c_str());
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
    ++totals_.holocron_updates;
    session_ui_.summary_entry = 0;  // the summary opens at the first (newest) row
    std::printf("holocron: chapter %d of %s added (%zu lines), tag %s%s%s\n", meta.chapter, meta.dialog.c_str(), lines, meta.tag.c_str(),
                meta.popup ? ", popup" : "", meta.sfx ? ", sfx" : "");
    if (meta.popup) {
        session_ui_.summary_auto_open.disarm();
        session_ui_.summary_completed = false;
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
    if (bview_.active()) {
        const tactical::Aabb& b = bview_.start_info().bounds;
        if (b.max.x - b.min.x < 1.0e5f) {
            if (!bview_.space()) return ui::radar_square_box(b.min.x, b.min.y, b.max.x, b.max.y);
            box.min_x = b.min.x;
            box.min_y = b.min.y;
            box.max_x = b.max.x;
            box.max_y = b.max.y;
        }
    }
    return box;
}

// map1 t02 (MAP1_RADAR_TERRAIN_RE): the land radar's passability picture, built once per battle in the RadarMap.xml colours
// of the map's environment block (map info mini 0x06); no block (index >= 8) or a space battle: no picture. #69 t04: retail
// builds it at the land mode's activation and never repaints it, from the cells' EFFECTIVE flags [H] (radar_land_terrain),
// so begin_battle builds it from the grid as the setup left it, before any cinematic hides the HUD.
void App::build_radar_terrain() {
    if (!bview_.active() || !bview_.scene()) return;
    auto& radar = session_ui_.battle.radar;
    radar.terrain_built = true;
    radar.terrain.clear();
    const auto& si = bview_.start_info();
    const std::string_view biome = ui::radar_biome(si.terrain_type);
    if (bview_.space() || si.space || biome.empty() || si.land_passability.effective.empty()) return;
    const ui::RadarFieldPaint box = radar_world_box();
    std::array<float, 4> camera_box{};  // #320: the land camera box = the playable box
    const bool have_box = si.bounds.max.x - si.bounds.min.x < 1.0e5f;
    if (have_box) camera_box = {si.bounds.min.x, si.bounds.min.y, si.bounds.max.x, si.bounds.max.y};
    radar.terrain = radar_land_terrain(bview_.scene()->map(), si.land_passability.effective, si.land_passability.width,
                                       si.land_passability.height, radar_.settings.palette(biome), RadarDisplay::terrain_size,
                                       box.min_x, box.min_y, box.max_x, box.max_y, have_box ? &camera_box : nullptr);
}

void App::update_radar() {
    const render::FogRenderer& fog = bview_.fog();
    if (!bview_.active()) return;
    auto& radar = session_ui_.battle.radar;
    // Space asteroid fields (RadarMap.xml Space_Asteroid_Field_Color): the battle's SpaceFieldIndex, read once per battle.
    if (!radar.fields_built) {
        radar.fields_built = true;
        if (bview_.space()) {
            // #1069: each field object's ellipse from its drawn model box (half extents, without Scale_Factor: 0x362580
            // copies the ModelClass box as is [H]) at its position, using BattleView::StartInfo (zero live sim reads).
            const auto& si = bview_.start_info();
            const RadarFieldBoxFn box = [this, &si](int32_t id, float& x, float& y, float& hx, float& hy) {
                for (const auto& fo : si.space_field_objects) {
                    if (fo.id != id) continue;
                    const ui::Vec3 e = bview_.type_half_extents(fo.type, false);
                    x = fo.x;
                    y = fo.y;
                    hx = e.x;
                    hy = e.y;
                    return hx > 0.0f && hy > 0.0f;
                }
                return false;
            };
            radar.fields = radar_asteroid_fields(si.space_fields, box);
        }
        radar.fields_dirty = !radar.fields.empty();
    }
    if (!radar.take_update(!fog.processed().empty(), fog.stats().uploads)) return;
    uint32_t w = 0, h = 0;
    std::span<const uint8_t> vis;
    if (!fog.processed().empty()) {
        w = fog.grid().width();
        h = fog.grid().height();
        if (static_cast<size_t>(w) * h != fog.processed().size()) return;
        vis = fog.processed();  // the FowGrid order (row 0 = max y), which RadarImage::build takes as is (#1143)
    }
    ui::RadarFieldPaint paint = radar_world_box();  // the radar's world box (build_tactical_hud's map_min / max)
    if (!bview_.space() && w > 0 && h > 0) {  // #320: land fog covers the playable box, inside the square radar rect
        const terrain::FowGridDesc& fd = fog.grid().desc();
        paint.fog_box = true;
        paint.fog_min_x = fd.x0;
        paint.fog_min_y = fd.y0;
        paint.fog_max_x = fd.x1;
        paint.fog_max_y = fd.y1;
    }
    if (!radar.terrain_built) build_radar_terrain();  // normally built by begin_battle
    radar_.paint(radar, paint, vis, w, h, bview_.space());
    if (const auto* image = radar_.picture(radar))
        gpu_.hud.set_dynamic_page(ui::kHudPageRadar, image->width(), image->height(), image->rgba(), image->generation());
}

// ---- information screens fed from the sim (game_info.hpp) ----

// Galactic-map screens each frame: data-chart samples, story dialogs fired since the last frame (GALACTIC_DIALOGS §2:
// the mission holocron; IDD_STORY_DIALOG only for random-plot offers), the battle prompt (§1), auto-resolve results (§3)
// and the campaign end (campaign score).
void App::galactic_screens() {
    const auto panels = galactic_panels();
    if (!panels) return;
    session_ui_.holocron.sample(*panels);
    std::vector<StoryMovie> movies;
    std::vector<StoryDialogMeta> meta;
    std::vector<ui::StoryDialogInfo> dialogs;
    if (session_) {
        sync_story_scripts(*session_, data_, session_ui_.story_scripts, session_ui_.story_loads);  // GALACTIC_DIALOGS §2.8: scripts load with their plots
        dialogs = new_story_dialogs(*session_, session_ui_.story_scripts, ui_.text, session_ui_.playback.dialog_cursor(), &movies, &meta);
    } else if (game::live_session_host_ptr(session_ui_.live_sim)) {
        dialogs = take_live_story_dialogs(&movies, &meta);
    }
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
                ++totals_.story_cues;
            }
            continue;
        }
        // ui ask 11: the talking head (MOVIE looped / MOVIE_ONCE) plays in the dialog's portrait: a GUI image page named
        // after the movie, filled with the movie's frames (StoryDialogInfo::image = that name).
        if (!movies.empty() && i.image.empty()) i.image = movies.front().name;
        if (info_ui_.dialogs.show_story(i)) {
            ++totals_.story_dialogs;
            offer = true;
        }
    }
    for (const StoryMovie& m : movies) {
        if (!offer) break;  // [port] holocron chapters play no movie of their own; MULTIMEDIA rewards drive Movie_galactic
        std::string err;
        if (open_advisor_movie(m.name, m.loop, &err)) {
            const int32_t page = ui_.pages.page(m.name);
            advisor_.begin_story(page);
            // Marked loaded at once (the movie's size) so the page loader never looks for a texture of that name.
            if (page >= 0) ui_.pages.set_loaded(static_cast<uint16_t>(page), advisor_movie_.width(), advisor_movie_.height());
        } else {
            std::fprintf(stderr, "story movie %s: %s\n", m.name.c_str(), err.c_str());
        }
    }
    // The open story dialog's script clock (wall time, presentation only): lines appear at their WAITs, SFX / DIALOG cues
    // play once.
    std::vector<ui::StoryDialogCue> cues;
    info_ui_.dialogs.update_story(now_s_, &cues);
    for (const ui::StoryDialogCue& c : cues) {
        if (c.kind == ui::StoryDialogCue::Kind::Speech) audio_.speech(c.event);
        else audio_.ui(c.event);
        ++totals_.story_cues;
    }
    if (advisor_.story_playing() && !ui_.gui.find(ui::dlg::kStory)) {  // the talking head ends with its dialog
        advisor_movie_.stop(audio_);
        gpu_.hud.clear_image_page(kAdvisorPage);
        advisor_.end_story();
    }
    if (session_ui_.story_summary_open && !ui_.gui.find(ui::dlg::kStorySummary)) session_ui_.story_summary_open = false;  // closed by Esc
    // [port: Gabriel, 2026-11-13; #1528] a new campaign opens the mission holocron at its first chapter, once no story
    // dialog, locked cinematic/setup or battle prompt is up; a campaign that adds no chapter in its first 300 unlocked
    // ticks never opens it.
    const bool summary_blocked =
        session_ui_.story_summary_open || story_controls_locked() || ui_.gui.find(ui::dlg::kStory) != nullptr || session_ui_.transition.choosing();
    if (session_ui_.summary_auto_open.step(panels->tick, !session_ui_.holocron_chapters.empty(), summary_blocked)) {
        session_ui_.summary_completed = false;
        session_ui_.summary_entry = 0;  // the newest row
        open_story_summary();
        std::printf("holocron: opened at campaign start\n");
    }
    if (panels->advisor.prompt.pending && !panels->advisor.prompt.linked && !session_ui_.transition.choosing())
        open_battle_prompt(*panels, panels->advisor.prompt);
    // #472: "overwhelming odds" takes the vote's default answer after AutoResolveVoteDefaultTimeOut (wall clock).
    if (session_ui_.transition.vote_due(now_s_))
        answer_battle_prompt(session_ui_.transition.prompt.vote_auto);
    // the linked record's banner (it can also go down without Begin, e.g. a loaded save shows it again).
    if (session_ui_.transition.choosing() && session_ui_.transition.prompt.linked && !panels->advisor.linked_banner_up)
        session_ui_.transition.dismiss_linked();
    if (!session_ui_.transition.choosing() && panels->advisor.prompt.pending && panels->advisor.prompt.linked)
        open_linked_banner(*panels, panels->advisor.prompt);
    {
        const auto& log = panels->advisor.conflict_log;
        while (session_ui_.transition.log_seen < log.size()) {
            const galactic::ConflictLogEntry& e = log[session_ui_.transition.log_seen++];
            if (e.how == 1) auto_resolve_result(*panels, e);
        }
    }
    // q6 t34 (legacy docs/re/Q6_T27_ELIM_END_TIMING.md §2 [H]): a ready monitor shows the end screen only while no message box is up and
    // no Bink movie is open; the advisor hint texts hold it through the Light_Loop they keep open.
    if ((!session_ || session_->spec().kind == SessionKind::Campaign) && !session_ui_.campaign_over && end_screen_clear())
        if (const int32_t o = panels->advisor.victory_outcome; o != 0) show_campaign_end(o > 0);  // Int-verify
}

bool App::end_screen_clear() const {
    // [port] the hint text and the encyclopedia pop-up are tested themselves too, so the hold is the same when the Light_Loop
    // movie cannot open (no FFmpeg Bink decoder): in retail they hold the end screen only through that movie.
    return info_ui_.screens.message_dialog().empty() && !full_movie_.playing() && !advisor_movie_.playing() &&
           !session_ui_.presenter.hint_up(now_s_) && encyclopedia().stage() != ui::EncyclopediaPanel::Stage::Shown;
}

// a planet owner's name in the changed-hands line (the faction's Text_ID); [port] no player: "Neutral".
std::u32string App::owner_label(int32_t player) const {
    std::u32string s = faction_label(player);
    // [name-ok: display text fallback when the text file lacks TEXT_FACTION_NEUTRAL, not a faction rule]
    if (s.empty()) s = txt("TEXT_FACTION_NEUTRAL", U"Neutral");
    return s;
}

void App::show_campaign_end(bool victory) {
    const auto panels = galactic_panels();
    if (!panels) return;
    session_ui_.campaign_over = true;
    // ui1 t05 (legacy docs/re/GAME_SCORING.md §7): the dialog's values come from the GameScoring script (galactic stats, tactical = false).
    ScoringStats stats;
    if (!session_) {
        if (const auto* live = game::live_session_host_ptr(session_ui_.live_sim))
            if (const auto cend = live->campaign_end()) {
                stats.ok = cend->scoring_ok;
                stats.military = cend->military;
                stats.conquest = cend->conquest;
                stats.kill = cend->kill;
                stats.title_key = cend->title_key;
            }
    } else {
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
    ui::CampaignScoreInfo score = campaign_score(*panels, ui_.text, victory, session_ui_.tally, stats);
    // mcx4 t14 (MCX4_T14_RE_ANSWERS "Faction.Victory_Text family"): the local faction's victory / defeat text (the list's
    // first line [M: the control]) and win / lose image (land or space by the unsynced UI random).
    if (const auto* me_entry = panels->diplomacy.find_player(local_player()); me_entry && me_entry->faction < data_.rules.factions.size()) {
        const galactic::FactionRules& fr = data_.rules.factions[me_entry->faction];
        const game::GameOverArt art = game::game_over_art(
            victory, game::game_over_pick_land(camera_.rng.range(0, 1)),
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
    if (!info_ui_.screens.show_campaign_score(score)) control().notes.push_back("campaign score dialog missing");
    {  // Music_Event_Strategic_Win / _Lose (mode 16); a lost campaign names the winner as the enemy faction, as
       // the battle end does (the _Vs_Faction row first).
        std::string winner;
        const auto* win_entry = panels->diplomacy.find_player(panels->advisor.victory_winner);
        if (!victory && win_entry) winner = win_entry->faction_name;
        audio_.campaign_end(victory, winner);
        // #725 (0x92bb0 [H]): the winner faction's win / finale movies, then the Credits loop, behind the score dialog.
        game::CampaignEndMovies m;
        if (win_entry && win_entry->faction < data_.rules.factions.size()) {
            const galactic::FactionRules& fr = data_.rules.factions[win_entry->faction];
            m = game::campaign_end_movies(panels->advisor.story_gates.campaign_victory_movie, panels->advisor.victory_how,
                                          fr.xml_text("Superweapon_Win_Movie"),  // ledger: consumes Faction.Superweapon_Win_Movie
                                          fr.xml_text("Generic_Win_Movie"),      // ledger: consumes Faction.Generic_Win_Movie
                                          fr.xml_text("Finale_Movie"),           // ledger: consumes Faction.Finale_Movie
                                          fr.xml_text("Finale_Movie_2"),         // ledger: consumes Faction.Finale_Movie_2
                                          fr.xml_text("Post_Credits_Movie"));    // ledger: consumes Faction.Post_Credits_Movie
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
        if (!full_movie_.open(data_, audio_, m.name, m.loop, &err)) control().notes.push_back("campaign end movie " + m.name + ": " + err);
    }
}

// The holocron (IDD_DROID_LOG / DATA_CHART / TECH_TREE_* / SUMMARY_SCREEN_*): every page's data from the galaxy, then
// the page; switching pages inside keeps the data (InfoScreens).
void App::open_holocron(ui::InfoPage page) {
    const auto panels = galactic_panels();
    if (!panels) return;
    ui::DroidLogInfo dl = session_ ? session_ui_.holocron.droid_log(*session_, data_, ui_.text, session_ui_.droid_rows, session_ui_.droid_row_colors)
                                   : session_ui_.holocron.droid_log(*panels, data_, ui_.text, session_ui_.droid_rows, session_ui_.droid_row_colors);  // #2039
    dl.hints = session_ui_.presenter.any_advisor();  // HUD_GAPS §10.2: checked when any mode's advisor hints are on
    info_ui_.dialogs.set_droid_log(std::move(dl));
    info_ui_.dialogs.set_data_chart(session_ui_.holocron.chart(*panels, data_, ui_.text));
    info_ui_.dialogs.set_tech_tree(session_ui_.holocron.tech_tree(*panels, data_, ui_.hud_types, local_player(), false));
    info_ui_.dialogs.set_summary(session_ui_.holocron.summary(*panels, data_, ui_.text, ui_.hud_types, local_player()));
    if (!info_ui_.dialogs.show_info(page)) control().notes.push_back("holocron page missing");
}

// GALACTIC_DIALOGS §2.2 / §2.8: IDD_STORY_SUMMARY_DIALOG from the sim's holocron list (holocron_summary): the tab's
// records newest first, labelled by their chapter's first TEXT line, the selected record's chapter as the recap. Showing a
// record marks it read (0x1089e0; its row dims from now on). Opening stops the holocron flash and holds the ticks until it
// closes (the summary's galactic pause in single player).
void App::open_story_summary() {
    auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if (!session_ && !live) return;
    HolocronSummaryView v;
    std::string campaign_name;
    if (session_) {
        sync_story_scripts(*session_, data_, session_ui_.story_scripts, session_ui_.story_loads);
        v = holocron_summary(*session_, session_ui_.story_scripts, ui_.text, session_ui_.summary_completed, session_ui_.summary_entry);
        campaign_name = session_->spec().campaign;
    } else {
        sync_live_story_scripts();
        v = holocron_summary_from_records(live->holocron_records(), session_ui_.story_scripts, ui_.text,
                                          session_ui_.summary_completed, session_ui_.summary_entry);
        campaign_name = live->snapshot().spec.campaign;
    }
    const data::CampaignDef* c = data_.db.find_campaign(campaign_name);
    v.info.show_completed_tab = completed_tab_shown(c ? c->raw_value("Show_Completed_Tab") : std::string_view(), c != nullptr);  // ledger: consumes Campaign.Show_Completed_Tab
    session_ui_.summary_rows = std::move(v.row_ids);
    if (v.info.selected >= 0 && static_cast<size_t>(v.info.selected) < session_ui_.summary_rows.size())
        session_ui_.summary_entry = session_ui_.summary_rows[static_cast<size_t>(v.info.selected)];
#ifdef ALAMO_SIM_HAVE_STORY
    if (v.selected_index != SIZE_MAX) {
        if (session_)
            if (sim::StorySession* story = session_->host().story()) story->mark_holocron_read(v.selected_index);
        if (!session_) (void)live->mark_holocron_read(v.selected_index);
    }
#endif
    if (!info_ui_.dialogs.show_story_summary(v.info)) {
        control().notes.push_back("story summary dialog missing");
        return;
    }
    session_ui_.holocron_flash = false;
    session_ui_.story_summary_open = true;
}

bool App::story_controls_locked() const {
#ifdef ALAMO_SIM_HAVE_STORY
    if (session_ui_.presenter.controls_locked()) return true;  // the LOCK_CONTROLS reward (distinct from the Lua call, §5.1)
#ifdef ALAMO_GAME_HAVE_CONTROLS
    if (screen() == Screen::Battle && bview_.active()) {
        if (const auto pub = bview_.latest_publication()) {
            if (const auto hc = published_hud_copy(*pub)) return hc->meta().controls_locked;
        }
    }
#endif
    if (sim::StorySession* story = session_ ? session_->host().story() : nullptr)
        if (const lua::PresentationLog* log = story->presentation()) return log->state().controls_locked;
    if (!session_ && game::live_session_host_ptr(session_ui_.live_sim) != nullptr)
        return session_ui_.live_story.state.controls_locked;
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
    if (!session_ && game::live_session_host_ptr(session_ui_.live_sim) != nullptr)
        return session_ui_.live_story.state.controls_locked;
#endif
    return false;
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
            float z = 0.0f;
            tactical::Vec3 p{};
            for (int i = 0; i < 4; ++i) {
                if (!ui::ray_plane_z(ray, z, p)) return;
                z = m->terrain.sample_height(p.x, p.y);
            }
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

void App::update_cursor(ui::HudDrawList& dl) {
    // ui ask 1: one cursor - the OS arrow is hidden over the window while the game draws its own.
    const bool locked_orbit = win_.cursor_locked() ||
                              (!menu_.paused && !ui_.gui.has_focus() && screen() == Screen::Battle && bview_.active() &&
                               bview_.camera().wants_cursor_lock());
    if (cinematic_hides_cursor() || locked_orbit) {  // cinematic mode or Tactical 360 orbit/roll lock hides both cursors
        set_os_cursor_hidden(true);
        return;
    }
    set_os_cursor_hidden(controls_.cursor_ok && !opt_.hidden);
    if (!controls_.cursor_ok) return;
    ui::CursorContext c;
    c.movie = screen() == Screen::Movie;
    c.busy = screen() == Screen::SessionLoad;
    if (screen() == Screen::Battle && session_ui_.battle.targeting.picks().is(game::WorldPick::Reinforcement))
        c.over_ui = over_tactical_ui();
    else
        c.over_ui = controls_.routed.hover_component >= 0 || ui_.gui.hit(controls_.world.mouse_x(), controls_.world.mouse_y());
    // #477 (0x2f5fee): POINTER_TACTICAL_SELL over the tactical_sell button.
    c.over_sell = screen() == Screen::Battle && controls_.routed.hover_component >= 0 &&
                  controls_.routed.hover_component == ui_.tactical_hud.sell_component();
    c.drag_selecting = controls_.world.button(ui::Button::Left).dragging && screen() == Screen::Battle && !session_ui_.battle.hud.input.dragged();  // #1291
    c.selection = !session_ui_.orders.selection().empty();
    if (screen() == Screen::Galactic) {
        c.scrolling = gview_.camera().dragging();  // POINTER_MAP_SCROLLING_MODE while the map is dragged
        const ui::GalacticDrag& d = ui_.galactic_hud.drag();
        c.fleet_drag = d.active;
        c.drop_on_fleet = d.over_fleet;
        c.drop_on_planet = d.over_planet >= 0;
        c.drop_valid = d.valid;
        if (const uint32_t target = session_ui_.panels.feed ? session_ui_.panels.feed->planet_id(d.over_planet) : 0; target) {
            const auto panels = galactic_panels();
            if (panels && !game::galactic_move_target_revealed(*panels, target))
                c.drop_valid = false;  // GRC 1.1: an unrevealed planet is no drop target
        }
    } else if (screen() == Screen::Battle) {
        c.over_draggable = c.over_ui && ui_.tactical_hud.draggable_reinforcement(controls_.routed.hover_component);
        const auto drag = bview_.camera().drag();
        c.rotating = drag == ui::TacticalCameraController::Drag::Rotate || drag == ui::TacticalCameraController::Drag::Roll;
        c.scrolling = drag == ui::TacticalCameraController::Drag::Pan;
        // the hovered object decides the plain cursor (ATTACK / out of range / CANT_ATTACK, SELECT, GARRISON_IN,
        // MOVE / CANT_MOVE). [port] rules (legacy docs/PHASE4.md "UI1 cursor"): see fill_cursor_hover.
        bview_.set_hover(0);  // fill_cursor_hover sets the object under the cursor
        if (!c.over_ui && bview_.active()) fill_cursor_hover(c);
        // A running pick: the targeted-ability cursor (valid on a hit object / any ground point) or the landing-point one.
        if (!c.over_ui && bview_.active()) {
            const auto live_tm = [&]() -> const sim::TacticalMode* {
                if (bench_live_battle()) return nullptr;
                const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
                return tm;
            };
            const sim::TacticalMode* tm = live_tm();
            const auto tb = tm ? sim::live_battle_view(battle()) : std::optional<sim::LiveBattleReadView>{};
            const ui::TargetingController& targeting = session_ui_.battle.targeting.picks().ability();
            if (session_ui_.battle.targeting.picks().is(game::WorldPick::Ability)) {
                bool hit_friendly = false;
                if (targeting.target_kind() == ui::TargetKind::Object) {
                    const ui::View v = ui::make_view(bview_.camera_params(targets_.width, targets_.height), targets_.width, targets_.height);
                    const tactical::Ray ray = ui::pixel_ray(v, controls_.world.mouse_x(), controls_.world.mouse_y());
                    if (tm && tb) {
                        tactical::QueryContext qc;
                        const auto hit = ui::pick_world(tm->trees().all(), v, ray, tactical::kSkipDead, qc, world_pick_tests());
                        c.target_valid = hit.has_value();  // no object under the cursor: the pick keeps waiting
                        hit_friendly = hit && !tb->is_enemy(local_player(), tb->combat_owner(static_cast<tactical::combat::ObjectId>(hit->id)));
                    } else if (const auto pub = bview_.latest_publication()) {
                        if (const auto pv = published_pick_view(*pub)) {
                            const auto poses = displayed_poses_from_objects(bview_.frame().objects);
                            const auto hit = game::pick_displayed_world(*pv, poses, v, ray);
                            c.target_valid = hit.has_value();
                            const game::PublishedPickObject* po = hit ? pv->find(static_cast<uint32_t>(hit->id)) : nullptr;
                            hit_friendly = po && !pv->is_enemy(po->owner);
                        }
                    }
                }
                c.targeting = ui::ability_pick_cursor(targeting.target_kind(), targeting.ability_type(), bview_.space(), hit_friendly);
            } else if (session_ui_.battle.targeting.picks().is(game::WorldPick::Reinforcement)) {
                c.targeting = ui::CursorContext::Targeting::Reinforcement;
                const uint32_t held = ui_.tactical_hud.dragged_reinforcement();
                c.reserve_drag = bview_.space() && held && held == session_ui_.battle.targeting.picks().reinforcement_unit();
                c.target_valid = session_ui_.battle.targeting.drop_valid();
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
        // HUD_GAPS §1.4: repair cursor for a damaged friendly hard point when the selection can repair it.
        const auto hardpoints = session_ui_.battle.hud.hardpoints();
        if (!c.over_ui && c.selection && c.targeting == ui::CursorContext::Targeting::None && !hardpoints.empty() && bview_.active()) {
            const ui::View v = ui::make_view(bview_.camera_params(targets_.width, targets_.height), targets_.width, targets_.height);
            const int32_t r = ui::reticle_at(ui_.tactical_hud.canvas(), v, ui_.tactical_config.reticles, hardpoints,
                                             static_cast<float>(controls_.world.mouse_x()), static_cast<float>(controls_.world.mouse_y()), now_s_);
            if (r >= 0) {
                const ui::HudHardPoint& hp = hardpoints[static_cast<size_t>(r)];
                if (!hp.enemy && hp.health < 1.0f && !hp.repairing && selection_can_repair())
                    c.targeting = ui::CursorContext::Targeting::Repair;
            }
        }
    }
    controls_.cursor.update(ui::choose_pointer(c), now_s_);
    controls_.cursor.build(dl, ui_.gui.canvas(), {static_cast<float>(controls_.world.mouse_x()), static_cast<float>(controls_.world.mouse_y())}, now_s_);
}

// Panels of the current screen into `lists` (one draw list per open panel; their shells follow open()).
void App::build_panels(std::vector<ui::HudDrawList>& lists) {
    auto& panels = session_ui_.panels;
    ui::HeroPanelFrame hf;
    hf.faction_alt = ui_.faction_alt();
    hf.shells_loaded = ui_.panel_shells_ok;
    hf.time = now_s_;
    hf.cursor_px = {static_cast<float>(controls_.world.mouse_x()), static_cast<float>(controls_.world.mouse_y())};
    hf.dialog_has_focus = ui_.gui.has_focus();
    // Hero roster (battle): the local player's named heroes on the map, and the types with Show_Hero_Head.
    std::vector<ui::HeroEntry> heroes;
    panels.hero_types.clear();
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
                bool container_resolved = false;
#ifdef ALAMO_GAME_HAVE_CONTROLS
                if (const auto pub = bview_.latest_publication()) {
                    if (const auto hc = published_hud_copy(*pub)) {
                        if (const uint32_t c = hc->container_of(static_cast<uint32_t>(o.id)); c != 0) e.container = c;
                        container_resolved = true;
                    }
                }
#endif
                if (!container_resolved) {
                    if (const sim::TacticalBattle* b = battle())
                        if (const tactical::combat::ObjectId c = sim::LiveBattleReadView(*b).container_of(static_cast<tactical::combat::ObjectId>(o.id));
                            c != tactical::combat::kNoObject)
                            e.container = static_cast<uint32_t>(c);
                }
                e.tooltip = type_label(data_, ui_.text, o.type);
                panels.hero_types.emplace_back(e.object, o.type);
                heroes.push_back(e);
            }
    // HUD_GAPS §3.2: the galactic roster (good set) every frame - the local player's named heroes on the map, then the
    // ones being built / awaiting respawn, max 11.
    const bool galactic = screen() == Screen::Galactic;
    const auto gp = galactic ? galactic_panels() : nullptr;
    if (gp) {
        heroes = galactic_hero_entries(*gp, [this](uint32_t t) { return type_icon(t); }, session_ui_.orders.selection(), 11);
        for (ui::HeroEntry& e : heroes)
            if (const objects::TypeIndex t = data_.types.resolve_name(e.type_name); t != objects::kNone) {
                e.tooltip = type_label(data_, ui_.text, t);
                if (e.object != 0 && e.object != commands::kNoObject) panels.hero_types.emplace_back(e.object, t);
            }
        panels.galactic_hero_count = heroes.size();
    }
    hf.open = !heroes.empty();
    // FIXPASS_GALACTIC §2.1: the good bar is the local player's own (self / allied heroes), whatever the faction.
    hf.good = true;
    hf.tactical = screen() == Screen::Battle;
    hf.heroes = heroes;
    panels.heroes.build(hf);
    // P4 host: the open special dialog (captured into GalacticPanelSnapshot) feeds its panel from the immutable snapshot.
    const uint32_t kind = panel_kind();
    const auto* sd = gp && gp->actions.special_dialog.open ? &gp->actions.special_dialog : nullptr;
    PlanetIndex pi = kInvalidPlanet;
    uint32_t planet_id = commands::kNoObject;
    if (gp && kind) {
        planet_id = sd ? sd->planet_id : panels.preview_planet;
        pi = sd ? sd->planet : gp->planets.find_row(panels.preview_planet);
    }
    // #71 t08 / t01: the Neutralize_Hero and slice picks are GUI dialogs (IDD_NEUTRALIZE_HERO_DIALOG, IDD_SLICE_DIALOG), not
    // HUD panels. Each is open while the session's dialog of its kind is; a new one (another frame) is shown afresh, and the
    // rows' prices and pickable state follow the credits every frame. Their answers are ScreenAction NeutralizeHero / Slice
    // and the *Cancelled kinds.
    const auto sync = [&](uint32_t which, bool open, auto rows, auto show, auto set, auto close) {
        if (galactic && sd && gp && sd->kind == which) {
            if (open && panels.special_shown != sd->frame) {
                (info_ui_.dialogs.*close)();
                open = false;
            }
            if (!open) {
                (info_ui_.dialogs.*show)(rows());
                panels.special_shown = sd->frame;
            } else {
                (info_ui_.dialogs.*set)(rows());
            }
        } else if (open) {
            (info_ui_.dialogs.*close)();
        }
    };
    sync(galactic::kSpecialNeutralize, info_ui_.dialogs.neutralize_open(),
         [&] { return neutralize_dialog_rows(data_, ui_.text, sd->neutralize, gp->economy.local_credits); },
         &ui::InfoScreens::show_neutralize, &ui::InfoScreens::set_neutralize, &ui::InfoScreens::close_neutralize);
    sync(galactic::kSpecialSlice, info_ui_.dialogs.slice_open(),
         [&] { return slice_dialog_rows(*gp, data_, ui_.text); }, &ui::InfoScreens::show_slice,
         &ui::InfoScreens::set_slice, &ui::InfoScreens::close_slice);
    SpecialPanelData pd;
    if (gp && pi != kInvalidPlanet) pd = special_panel(*gp, data_, ui_.text, ui_.hud_types, kind, pi);
    panels.build_special(hf, galactic && pi != kInvalidPlanet ? kind : 0, planet_id, pd);
    // Panels may share a shell (market / slice): hide every panel shell, then show the open panels' active ones.
    for (ui::HudPanel* p : panels.all())
        for (const int32_t s : p->shells())
            if (s >= 0) ui_.panel_shells.set_visible(static_cast<uint32_t>(s), false);
    for (ui::HudPanel* p : panels.all()) {
        if (const int32_t s = p->active_shell(); s >= 0) ui_.panel_shells.set_visible(static_cast<uint32_t>(s), true);
        if (p->open()) lists.push_back(p->draw_list());
    }
}

}  // namespace alamo_game_app
