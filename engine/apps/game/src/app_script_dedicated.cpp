// alamo_game App: --smoke dedicated (#2046), a Galactic Conquest on the dedicated sim thread (--sim-thread dedicated)
// driven through the App: the session runs on the SimOwner and the App holds no inline GameSession. Checked at each step
// (a failed check: a "note:" line, smoke_ok = false; a step that cannot continue stops the run):
//   1. the first custom campaign (ALAMO_SMOKE_CAMPAIGN_SET picks another) starts on the dedicated sim thread and its
//      published ticks advance on the galactic map;
//   2. the pause key stops the galaxy and a second press resumes it; the HUD's options button opens the in-game menu,
//      which holds it too until Esc closes the menu (the skirmish checks its menu the same way); an own fleet's button
//      shows free slots only while it is dragged, and the menu ends the drag (#2220);
//   3. the holocron (advisor key, then the tech tree page) opens from the published panels and Esc closes it;
//   4. Save from the in-game menu's action writes a file through the owner's checkpoint, and Load of it replaces the
//      session with a new dedicated host: the galaxy runs on from the save's tick;
//   5. #2070: Quit to the main menu and Load of the same save from there: a dedicated host again, not an inline session;
//   6. #2069 / #2071: a space skirmish on the dedicated sim thread, driven by the probes' published state: select all, a
//      control group, a move order, the forces fighting and a save; the battle cam (Movie Mode) starts and keeps running;
//   7. the run ends with the dedicated session still running, so App::shutdown stops it (no end_session first).
// There is no presentation-on/off check: the dedicated sim thread records no command stream (App::crc_check).
// PNGs (--png-dir): game_smoke_dedicated_*.png. Saves: --saves-dir (default <png-dir>/saves).
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>

#include "alamo/data/values.hpp"
#include "script_steps.hpp"

namespace alamo_game_app::script {

namespace {

constexpr const char* kSaveName = "smoke_dedicated";
constexpr const char* kSkirmishSaveName = "smoke_dedicated_skirmish";
constexpr uint64_t kTicksToRun = 30;  // frames the galaxy or battle must advance to count as running

void fail(AppProbe& a, const std::string& step, const std::string& why) {
    std::fprintf(stderr, "dedicated: %s: FAILED: %s\n", step.c_str(), why.c_str());
    a.control().notes.push_back("dedicated " + step + ": " + why);
    a.control().smoke_ok = false;
}
bool stop(AppProbe& a, const std::string& step, const std::string& why) {
    fail(a, step, why);
    a.control().failed = true;
    a.quit();
    return true;
}

// Waits until the galaxy, or the battle, is kTicksToRun frames past where it was when the step began.
ScriptStep step_game_runs(std::string name) {
    auto from = std::make_shared<std::optional<uint64_t>>();
    return step_wait_owner(std::move(name), [from](AppProbe& a) {
        if (!a.dedicated_live()) return stop(a, "game runs", "the session is not on the dedicated sim thread");
        if (!*from) *from = a.game_clock();
        return a.game_clock() >= **from + kTicksToRun;
    }, 100);
}

ScriptStep step_menu(std::string name, ui::MenuAction act) {
    return step_wait(std::move(name), [act](AppProbe& a) {
        a.menu_action(act);
        return true;
    }, 10);
}

// The game stands still for two seconds of frames. The first frames let what was already under way arrive.
ScriptStep step_stands_still(std::string name) {
    auto n = std::make_shared<int>(0);
    auto held = std::make_shared<uint64_t>(0);
    return step_wait(std::move(name), [n, held](AppProbe& a) {
        if (*n == 15) *held = a.game_clock();
        if (++*n < 75) return false;
        if (a.game_clock() != *held) fail(a, "pause", "the game ran " + std::to_string(a.game_clock() - *held) + " frames");
        return true;
    }, 600);
}

// The HUD's options button opens the in-game menu, which holds the game until Esc closes it.
void add_game_menu_steps(std::vector<ScriptStep>& s, const std::string& where, const char* button) {
    s.push_back(step_wait("open the game menu " + where, [button](AppProbe& a) {
        a.hud_actions({ui::HudAction(ui::hud_act::ButtonPress{ui::command_button_of(button)})});
        return a.menu_paused() && a.ui().front.pause_menu_open();
    }, 10));
    s.push_back(step_stands_still("the menu holds the game " + where));
    s.push_back(step_key("close the game menu " + where, ui::vk::kEscape));
    s.push_back(step_wait("game menu closed " + where, [](AppProbe& a) { return !a.menu_dialog_open() && !a.menu_paused(); }, 120));
    s.push_back(step_game_runs("the game runs after the menu " + where));
}

// #2220: a click on an own fleet's map button selects the fleet, not its planet, and shows no free slot. Its drag shows
// them until the in-game menu opens; the button released over the menu drops nothing and the fleet is off the cursor.
ScriptStep step_fleet_drag_and_menu() {
    struct State {
        int phase = -3;  // below 0: the camera moved, its frame is not drawn yet
        size_t planet = 0, button = 0;  // the planets in turn, and the fleet buttons on screen, until one is the player's own
        ui::Vec2f at{};
        ClickState click;
    };
    auto st = std::make_shared<State>();
    return {"fleet drag and the game menu", [st](AppProbe& a, ui::InputFrame& f) {
                const ui::GalacticHud& hud = a.ui().galactic_hud;
                const auto check = [&a](bool ok, const char* why) {
                    if (!ok) fail(a, "fleet drag", why);
                };
                if (st->phase < 0) {
                    if (st->phase == -3) {
                        const std::vector<DrawnPlanet> planets = a.drawn_planets();
                        if (st->planet == planets.size()) {
                            check(false, "no own fleet button on the map");
                            return true;
                        }
                        const Vec3 p = planets[st->planet++].position;
                        a.galactic_camera().set_look_at({p.x, p.y, 0.0f});
                        st->button = 0;
                    }
                    ++st->phase;
                    return false;
                }
                if (st->phase == 0) {
                    std::vector<ui::Vec2f> fleets;
                    for (const ui::HudHitBox& h : hud.hit_boxes())
                        if (h.component == a.ui().components.find("g_planet_fleet"))
                            fleets.push_back(hud.canvas().canvas_to_pixel(0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y)));
                    if (st->button == fleets.size()) {
                        st->phase = -3;
                        return false;
                    }
                    st->at = fleets[st->button++];
                    st->click = {};
                    a.clear_selection();
                    a.select_planet(0);
                    st->phase = 1;
                }
                const auto x = static_cast<int32_t>(st->at.x), y = static_cast<int32_t>(st->at.y);
                if (st->phase == 1) {
                    if (click_at(st->click, f, x, y, ui::Button::Left)) st->phase = 2;
                    return false;
                }
                if (st->phase == 2) {  // the frame after the click shows the selection
                    ++st->phase;
                    return false;
                }
                const uint8_t left = ui::button_bit(ui::Button::Left);
                f.mouse_inside = true;
                f.mouse_x = x;
                f.mouse_y = y;
                if (st->phase == 3) {
                    if (a.selection().empty()) {  // not a fleet the player can select
                        st->phase = 0;
                        return false;
                    }
                    check(a.selected_planet() == 0, "the click on the fleet selected its planet");
                    check(!hud.stats().fleet_slots_shown, "a selected fleet shows the free slots");
                    f.buttons_down = f.buttons_pressed = left;
                    st->phase = 4;
                    return false;
                }
                f.mouse_x += 60;
                if (st->phase < 7) {
                    f.buttons_down = left;
                    ++st->phase;
                    return false;
                }
                if (st->phase == 7) {
                    f.buttons_down = left;
                    if (!hud.drag().active) {  // another player's fleet
                        f.buttons_down = 0;
                        f.buttons_released = left;
                        st->phase = 0;
                        return false;
                    }
                    check(hud.stats().fleet_slots_shown, "the drag shows no free slots");
                    a.hud_actions({ui::HudAction(ui::hud_act::ButtonPress{ui::command_button_of("b_option_g")})});
                    st->phase = 8;
                    return false;
                }
                if (st->phase == 8) {
                    if (!a.menu_paused()) return false;
                    f.buttons_released = left;
                    st->phase = 9;
                    return false;
                }
                if (st->phase == 9) {
                    f.keys_down.set(ui::vk::kEscape);
                    f.keys_pressed.set(ui::vk::kEscape);
                    st->phase = 10;
                    return false;
                }
                if (a.menu_paused()) return false;
                if (++st->phase < 14) return false;
                check(!hud.drag().active && !hud.stats().fleet_slots_shown, "the fleet stays on the cursor after the menu");
                a.clear_selection();
                return true;
            },
            6000};
}

void quit_to_menu(std::vector<ScriptStep>& s) {
    ui::MenuAction act;
    act.kind = ui::MenuAction::Kind::QuitToMainMenu;
    s.push_back(step_menu("quit to the main menu", act));
    s.push_back(step_wait("main menu", [](AppProbe& a) { return a.screen() == Screen::Menu && !a.dedicated_live(); }, 300));
}

// Loads kSaveName and waits for its galaxy to run on the owner.
void load_the_save(std::vector<ScriptStep>& s, const std::string& where, const std::shared_ptr<uint64_t>& saved_tick) {
    auto loads = std::make_shared<uint64_t>(0);
    s.push_back(step_wait("load " + where, [loads](AppProbe& a) {
        *loads = a.saves_loaded();
        ui::MenuAction act;
        act.kind = ui::MenuAction::Kind::LoadGame;
        act.save = kSaveName;
        a.menu_action(act);
        return true;
    }, 10));
    s.push_back(step_wait_owner("loaded on the dedicated sim thread " + where, [loads, saved_tick, where](AppProbe& a) {
        if (a.saves_loaded() == *loads || a.loaded_save() != save_path(a.saves_dir(), kSaveName)) return false;
        if (a.session() != nullptr) return stop(a, "load " + where, "the save loaded into an inline session");
        if (!a.dedicated_live() || a.screen() != Screen::Galactic) return false;
        if (a.live_tick() < *saved_tick) return false;  // the loaded session's first publication
        std::printf("dedicated: loaded %s %s, published tick %" PRIu64 "\n", kSaveName, where.c_str(), a.live_tick());
        return true;
    }, 60));
    s.push_back(step_game_runs("galaxy ticks after the load " + where));
}

void add_skirmish(std::vector<ScriptStep>& s) {
    s.push_back(step_wait("start the skirmish", [](AppProbe& a) {
        const std::vector<std::string> maps = skirmish_space_maps(a.data());
        if (maps.empty()) return stop(a, "skirmish", "no space skirmish map");
        ui::MenuAction act;
        act.kind = ui::MenuAction::Kind::StartSkirmish;
        act.map = maps.front();
        act.game_type = ui::kSkirmishGameSpace;
        a.menu_action(act);
        return true;
    }, 10));
    auto no_buy_screen = std::make_shared<bool>(false);
    s.push_back(step_wait("buy screen", [no_buy_screen](AppProbe& a) {
        *no_buy_screen = a.dedicated_live();  // a mod without one starts at once
        return *no_buy_screen || a.ui().gui.find(ui::dlg::kBuyUnits) != nullptr;
    }, 300));
    const size_t buy = s.size();
    s.push_back(step_click_control(ui::dlg::kBuyUnits, "IDC_NEXT_BUTTON"));
    gate_steps(s, buy, no_buy_screen);
    s.push_back(step_wait_owner("skirmish battle on the dedicated sim thread", [](AppProbe& a) {
        if (a.session() != nullptr) return stop(a, "skirmish", "the skirmish started on the inline session");
        return a.dedicated_live() && a.in_battle() && a.battle_active() && a.screen() == Screen::Battle && !a.battle_units().empty();
    }, 200));

    add_game_menu_steps(s, "in a battle", "b_option_t");

    auto no_units = std::make_shared<bool>(false);
    s.push_back(step_select_all(no_units));
    const size_t unit_steps = s.size();
    add_control_group_steps(s);
    s.push_back(step_encyclopedia("encyclopedia over a unit"));
    s.push_back(step_wait("camera on the local units", [](AppProbe& a) {
        camera_on_local_units(a);
        return true;
    }));
    s.push_back(step_move_ground());
    s.push_back(step_wait_owner("move routed", [](AppProbe& a) { return a.order_stats().moves >= 1; }, 30));
    gate_steps(s, unit_steps, no_units);

    s.push_back(step_hotkey("battle cam on", ui::hk::kMovieMode));
    auto from = std::make_shared<std::optional<uint32_t>>();
    s.push_back(step_wait_owner("battle cam runs", [from](AppProbe& a) {
        const std::optional<sim::BattleStats> stats = a.battle_stats();
        if (!stats) return stop(a, "battle cam", "no published battle facts");
        if (!*from) {
            if (!a.battle_cam_active()) return false;
            *from = stats->frames;
        }
        if (!a.battle_cam_active()) {
            fail(a, "battle cam", "it stopped after " + std::to_string(stats->frames - **from) + " battle frames");
            return true;
        }
        return stats->frames >= **from + 300;  // past the first shot: the chain picked again
    }, 60));
    s.push_back(step_shot("game_smoke_dedicated_battle_cam.png"));
    s.push_back(step_key("battle cam off", ui::vk::kEscape));
    s.push_back(step_wait("battle cam stopped", [](AppProbe& a) { return !a.battle_cam_active(); }, 300));

    const size_t fight = s.size();
    // step_combat counts frames as ticks, which only inline scripted play keeps; the owner ticks on the wall clock.
    s.push_back(step_wait_owner("attack the nearest enemy", [](AppProbe& a) {
        const int32_t me = a.local_player();
        const std::vector<ProbeUnit> units = a.battle_units();
        const auto mine = std::find_if(units.begin(), units.end(), [me](const ProbeUnit& u) { return u.owner == me && u.fights; });
        if (mine == units.end()) return stop(a, "attack", "no local combat unit in the published battle");
        const auto distance2 = [mine](const ProbeUnit& u) {
            const float dx = u.position.x - mine->position.x, dy = u.position.y - mine->position.y;
            return dx * dx + dy * dy;
        };
        const ProbeUnit* target = nullptr;
        for (const ProbeUnit& u : units)
            if (u.fights && a.hostile(me, u.owner) && (!target || distance2(u) < distance2(*target))) target = &u;
        if (!target) return false;
        std::vector<uint32_t> force;
        for (const ProbeUnit& u : units)
            if (u.owner == me && u.fights) force.push_back(static_cast<uint32_t>(u.id));
        std::printf("dedicated: %zu units attack %u, %.0f away\n", force.size(), static_cast<unsigned>(target->id), std::sqrt(distance2(*target)));
        a.submit_command(commands::ev::attack(static_cast<uint32_t>(target->id), std::move(force)));
        return true;
    }, 30));
    s.push_back(step_wait_owner("attack routed", [](AppProbe& a) { return a.order_stats().attacks >= 1; }, 30));
    s.push_back(step_click_hud("b_fast_forward_t"));
    s.push_back(step_wait_owner("shots fired", [](AppProbe& a) {
        const std::optional<sim::BattleStats> stats = a.battle_stats();
        if (!stats || stats->shots == 0) return false;
        std::printf("dedicated: battle frame %u, %" PRIu64 " shots\n", stats->frames, stats->shots);
        return true;
    }, 300));
    s.push_back(step_shot("game_smoke_dedicated_battle.png"));
    gate_steps(s, fight, no_units);

    auto written = std::make_shared<uint64_t>(0);
    s.push_back(step_wait("save the skirmish", [written](AppProbe& a) {
        *written = a.saves_written();
        ui::MenuAction act;
        act.kind = ui::MenuAction::Kind::SaveGame;
        act.save = kSkirmishSaveName;
        a.menu_action(act);
        return true;
    }, 10));
    s.push_back(step_wait_owner("skirmish save written", [written](AppProbe& a) { return a.saves_written() > *written; }, 60));
}

}  // namespace

void add_dedicated_steps(std::vector<ScriptStep>& s) {
    s.push_back(step_shot("game_smoke_dedicated_menu.png"));
    // 1. the campaign, started as the custom staging dialog's Play does.
    s.push_back(step_wait("start the campaign", [](AppProbe& a) {
        std::error_code ec;
        std::filesystem::remove(host_path(save_path(a.saves_dir(), kSaveName)), ec);  // a re-run's save
        const ui::CampaignMenu menu = ui::build_campaign_menu(a.data().db);
        const std::string want = env_or_empty("ALAMO_SMOKE_CAMPAIGN_SET");
        std::optional<ui::CampaignChoice> pick;
        for (const auto& set : menu.custom)
            for (const ui::CampaignChoice& c : set.factions)
                if (!pick && (want.empty() || ascii_iequals(c.campaign, want) || ascii_iequals(set.set, want))) pick = c;
        // A mod's script can start campaigns no menu lists (Thrawn's Revenge): those are found by name.
        for (const data::CampaignDef* c : a.data().db.campaigns_by_sort_order())
            if (!pick && c && !want.empty() && ascii_iequals(c->name, want)) pick = ui::CampaignChoice{c->name, std::string(::alamo::data::trim(c->starting_active_player))};
        if (!pick) return stop(a, "start", "no campaign" + (want.empty() ? std::string() : " named " + want));
        std::printf("script: dedicated smoke plays %s (%s)\n", pick->campaign.c_str(), pick->faction.c_str());
        ui::MenuAction act;
        act.kind = ui::MenuAction::Kind::StartCampaign;
        act.campaign = pick->campaign;
        act.faction = pick->faction;
        a.menu_action(act);
        return true;
    }, 10));
    s.push_back(step_wait_owner("galaxy on the dedicated sim thread", [](AppProbe& a) {
        if (a.screen() != Screen::Galactic) return false;
        if (a.session() != nullptr) return stop(a, "start", "the campaign started on the inline session");
        return a.dedicated_live() && a.galactic_settled();
    }, 200));
    close_auto_holocron(s);  // the campaign-start holocron holds the ticks (#2036: as inline play)
    s.push_back(step_game_runs("galaxy ticks on the owner"));
    s.push_back(step_shot("game_smoke_dedicated_galaxy.png"));

    // 2. pause and resume through the pause key (App::toggle_pause -> ControlOpKind::Pause / Resume).
    s.push_back(step_hotkey("pause key", ui::hk::kPause));
    s.push_back(step_wait("owner paused", [](AppProbe& a) { return a.sim_paused(); }, 300));
    s.push_back(step_stands_still("the galaxy stands still"));
    s.push_back(step_hotkey("resume key", ui::hk::kPause));
    s.push_back(step_wait("owner resumed", [](AppProbe& a) { return !a.sim_paused(); }, 300));
    s.push_back(step_game_runs("galaxy runs after resume"));
    add_game_menu_steps(s, "on the map", "b_option_g");
    s.push_back(step_fleet_drag_and_menu());

    // 3. the holocron from the published panels.
    s.push_back(step_hotkey("advisor key", ui::hk::kDroidAdvisor));
    s.push_back(step_wait("droid log shown", [](AppProbe& a) { return a.info().info_dialog() == ui::dlg::kDroidLog; }, 300));
    s.push_back(step_wait("tech tree page", [](AppProbe& a) {
        a.open_holocron(ui::InfoPage::TechTree);
        return !a.info().info_dialog().empty() && a.info().info_page() == ui::InfoPage::TechTree;
    }, 300));
    s.push_back(step_shot("game_smoke_dedicated_tech_tree.png"));
    s.push_back(step_key("close the holocron", ui::vk::kEscape));
    s.push_back(step_wait("holocron closed", [](AppProbe& a) { return a.info().info_dialog().empty(); }, 300));

    // 4. save through the owner's checkpoint, then load it on a new dedicated host.
    auto written = std::make_shared<uint64_t>(0);
    s.push_back(step_wait("save", [written](AppProbe& a) {
        *written = a.saves_written();
        ui::MenuAction act;
        act.kind = ui::MenuAction::Kind::SaveGame;
        act.save = kSaveName;
        a.menu_action(act);
        return true;
    }, 10));
    auto saved_tick = std::make_shared<uint64_t>(0);
    s.push_back(step_wait_owner("save written", [written, saved_tick](AppProbe& a) {
        if (a.saves_written() <= *written) return false;
        std::string desc, err;
        if (!read_save_header(save_path(a.saves_dir(), kSaveName), *saved_tick, desc, &err)) return stop(a, "save", err);
        if (*saved_tick == 0) fail(a, "save", "the file holds tick 0");
        std::printf("dedicated: saved %s at tick %" PRIu64 "\n", kSaveName, *saved_tick);
        return true;
    }, 60));
    s.push_back(step_game_runs("galaxy ticks after the save"));
    load_the_save(s, "in game", saved_tick);
    s.push_back(step_shot("game_smoke_dedicated_loaded.png"));

    // 5. the same save from the main menu, with no session running.
    quit_to_menu(s);
    load_the_save(s, "from the menu", saved_tick);
    s.push_back(step_shot("game_smoke_dedicated_menu_loaded.png"));

    // 6. a skirmish, fought.
    quit_to_menu(s);
    add_skirmish(s);
    // 7. no Quit: the run ends with the dedicated session live (App::shutdown stops its owner).
}

}  // namespace alamo_game_app::script
