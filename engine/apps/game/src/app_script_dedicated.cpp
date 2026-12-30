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
//   6. #2069 / #2071: a space skirmish on the dedicated sim thread, driven by the probes' published state: its load screen
//      waits for Begin (#2245); select all, a control group, an own object's hard points under the cursor, a move order,
//      the forces fighting and a save; the battle cam (Movie Mode) starts and keeps running. #2187: its quit shows the
//      results, then the skirmish setup, where the campaign's save loads again;
//   7. the run ends with the dedicated session still running, so App::shutdown stops it (no end_session first).
// There is no presentation-on/off check: the dedicated sim thread records no command stream (App::crc_check).
// PNGs (--png-dir): game_smoke_dedicated_*.png. Saves: --saves-dir (default <png-dir>/saves).
#include "alamo/core/log.hpp"
#include <windows.h>
// after windows.h
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>

#include "alamo/data/values.hpp"
#include "alamo/vfs/vfs.hpp"
#include "script_steps.hpp"

namespace alamo_game_app::script {

namespace {

constexpr const char* kSaveName = "smoke_dedicated";
constexpr const char* kSkirmishSaveName = "smoke_dedicated_skirmish";
constexpr uint64_t kTicksToRun = 30;  // frames the galaxy or battle must advance to count as running

void fail(AppProbe& a, const std::string& step, const std::string& why) {
    alamo::log::errorf("dedicated", "%s: FAILED: %s", step.c_str(), why.c_str());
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

// The game stands still across 20 frames. The first 5 frames let what was already under way arrive.
ScriptStep step_stands_still(std::string name) {
    auto n = std::make_shared<int>(0);
    auto held = std::make_shared<uint64_t>(0);
    return step_wait(std::move(name), [n, held](AppProbe& a) {
        if (*n == 5) *held = a.game_clock();
        if (++*n < 25) return false;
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
// A mod's campaign may start without a fleet.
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
                        if (std::ranges::none_of(planets, &DrawnPlanet::own_fleet) && vfs::has_mod_layer(*a.data().vfs)) {
                            std::printf("dedicated: fleet drag skipped, no fleet of the player's orbits a planet in this campaign\n");
                            return true;
                        }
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

// #2187: the results first, then the skirmish setup.
void quit_skirmish(std::vector<ScriptStep>& s) {
    ui::MenuAction act;
    act.kind = ui::MenuAction::Kind::QuitToMainMenu;
    s.push_back(step_menu("quit the skirmish", act));
    s.push_back(step_wait("the skirmish's results", [](AppProbe& a) {
        return a.battle_end_open() && a.ui().gui.find(ui::dlg::kBattleEnd) != nullptr;
    }, 300));
    s.push_back(step_shot("game_smoke_dedicated_skirmish_results.png"));
    s.push_back(step_key("close the results", ui::vk::kEscape));  // Esc is Continue (#2272)
    s.push_back(step_wait("skirmish setup", [](AppProbe& a) {
        return a.screen() == Screen::Menu && !a.dedicated_live() && a.ui().gui.find("IDD_SKIRMISH_STAGING_DIALOG") != nullptr;
    }, 300));
    s.push_back(step_shot("game_smoke_dedicated_skirmish_setup.png"));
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

// #2215, #2216: the cursor on an own ship or station with hard points shows them. The camera puts each in turn at the
// screen's centre, where the idle cursor is: one can stand behind another, or have open space at its own centre.
ScriptStep step_hard_points() {
    auto n = std::make_shared<uint32_t>(0);
    return step_wait("hard points of the object under the cursor", [n](AppProbe& a) {
        constexpr uint32_t kFramesEach = 30;
        if (a.ui().tactical_hud.stats().reticles > 0) {
            std::printf("dedicated: object %u under the cursor shows %u hard points\n", a.hover_ship(), a.ui().tactical_hud.stats().reticles);
            return true;
        }
        std::vector<DrawnUnit> armed = a.drawn_units();
        std::erase_if(armed, [&a](const DrawnUnit& o) {
            return o.owner != a.local_player() || a.data().types.get_list(o.type, "HardPoints").empty();
        });
        const uint32_t aim = *n / kFramesEach;
        if (aim >= armed.size()) {
            fail(a, "hard points", "none shown on any of " + std::to_string(armed.size()) + " own objects that have them");
            return true;
        }
        if ((*n)++ % kFramesEach == 0) {
            const Vec3& at = armed[aim].position;
            a.battle_camera().jump_to({at.x, at.y, at.z});
        }
        return false;
    });
}

// #2256: the command bar's ability buttons, for units selected while the battle stands still.
void add_paused_selection(std::vector<ScriptStep>& s) {
    s.push_back(step_hotkey("pause the battle", ui::hk::kPause));
    s.push_back(step_wait("battle paused", [](AppProbe& a) { return a.sim_paused(); }, 300));
    s.push_back(step_wait("nothing selected", [](AppProbe& a) {
        camera_on_local_units(a);
        a.clear_selection();
        return a.ui().tactical_hud.stats().ability_buttons == 0;
    }, 60));
    s.push_back(step_drag_box("game_smoke_dedicated_drag_box.png"));
    auto n = std::make_shared<int>(0);
    s.push_back(step_wait("ability buttons of units selected in a pause", [n](AppProbe& a) {
        if (const uint32_t shown = a.ui().tactical_hud.stats().ability_buttons; shown > 0) {
            std::printf("dedicated: %u ability buttons for %zu units selected in a pause\n", shown, a.selection().size());
            return true;
        }
        if (++*n < 150) return false;
        fail(a, "ability buttons", "none for " + std::to_string(a.selection().size()) + " selected units");
        return true;
    }));
    s.push_back(step_shot("game_smoke_dedicated_abilities.png"));
    s.push_back(step_hotkey("resume the battle", ui::hk::kPause));
    s.push_back(step_wait("battle resumed", [](AppProbe& a) { return !a.sim_paused(); }, 300));
}

void start_skirmish(std::vector<ScriptStep>& s, const std::string& map) {
    s.push_back(step_wait("start the skirmish", [map](AppProbe& a) {
        const std::vector<std::string> maps = map.empty() ? skirmish_space_maps(a.data()) : std::vector{map};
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
    add_buy_steps(s, "_CORVETTE");  // two types: a selection with two cards (add_card_click_steps)
    add_buy_steps(s, "_SQUADRON");
    s.push_back(step_click_control(ui::dlg::kBuyUnits, "IDC_NEXT_BUTTON"));
    gate_steps(s, buy, no_buy_screen);
    // #2245: the load screen waits for Begin, and the battle with it.
    s.push_back(step_wait_owner("skirmish loaded on the dedicated sim thread", [](AppProbe& a) {
        if (a.session() != nullptr) return stop(a, "skirmish", "the skirmish started on the inline session");
        return a.dedicated_live() && a.in_battle() && a.battle_active() && a.screen() == Screen::BattleLoad && a.ui().load.ready();
    }, 200));
    s.push_back(step_stands_still("the battle waits for Begin"));
    s.push_back(step_shot("game_smoke_dedicated_skirmish_load.png"));
    s.push_back(step_load_begin());
    s.push_back(step_wait_owner("skirmish battle shown", [](AppProbe& a) {
        return a.screen() == Screen::Battle && !a.battle_units().empty();
    }, 60));
    s.push_back(step_game_runs("the battle runs after Begin"));
}

void add_skirmish(std::vector<ScriptStep>& s) {
    start_skirmish(s, {});

    add_game_menu_steps(s, "in a battle", "b_option_t");

    auto no_units = std::make_shared<bool>(false);
    s.push_back(step_select_all(no_units));
    const size_t unit_steps = s.size();
    add_control_group_steps(s);
    add_card_click_steps(s);
    s.push_back(step_encyclopedia("encyclopedia over a unit"));
    s.push_back(step_hard_points());
    s.push_back(step_shot("game_smoke_dedicated_hard_points.png"));
    add_paused_selection(s);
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

// The campaign, started as the custom staging dialog's Play does.
ScriptStep step_start_campaign() {
    return step_wait("start the campaign", [](AppProbe& a) {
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
    }, 10);
}

// The process's private memory (the driver's too) and what its heap has given out of what it holds.
std::string memory_report() {
    PROCESS_MEMORY_COUNTERS_EX process{};
    (void)GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&process), sizeof process);
    HEAP_SUMMARY heap{};
    heap.cb = sizeof heap;
    (void)HeapSummary(GetProcessHeap(), 0, &heap);
    const auto mib = [](uint64_t bytes) { return std::to_string(bytes >> 20); };
    return "private " + mib(process.PrivateUsage) + " MiB, heap " + mib(heap.cbAllocated) + " of " + mib(heap.cbCommitted);
}

// ALAMO_SMOKE_SOAK=<seconds> (opt-in, #2260): a game that only runs, with its memory printed every 5 s ("soak:" lines).
// It is the campaign of ALAMO_SMOKE_CAMPAIGN_SET, or the saves of ALAMO_SMOKE_SOAK_SAVE (names, comma-separated, each
// played in turn; a battle's save too, which ends 5 s after the return to the map). --sim-thread inline works as well.
// With ALAMO_SMOKE_INVADE=1 the new campaign goes on to a land battle; the order needs the inline session, and the
// battle's [AutoSave] is a save to soak on the dedicated thread. The run ends with the session live, as a closed window.
void add_soak_steps(std::vector<ScriptStep>& s, int seconds, const std::string& save) {
    const bool invade = save.empty() && env_or_empty("ALAMO_SMOKE_INVADE") == "1";
    auto no_battle = std::make_shared<bool>(false);
    if (!save.empty()) {
        ui::MenuAction load;
        load.kind = ui::MenuAction::Kind::LoadGame;
        load.save = save;
        s.push_back(step_menu("load " + save, load));
    } else {
        s.push_back(step_start_campaign());
        s.push_back(step_wait_owner("galaxy", [](AppProbe& a) { return a.screen() == Screen::Galactic && a.galactic_settled(); }, 300));
        close_auto_holocron(s);
    }
    if (invade) {
        s.push_back(answer_ai_attacks(step_galactic_invade(no_battle)));
        s.push_back(step_wait("begin the invasion", [no_battle](AppProbe& a) {
            if (*no_battle) return true;
            if (!a.choice_open()) return false;
            a.hud_actions({ui::HudAction(ui::hud_act::BattleBegin{})});
            return !a.choice_open();
        }, 6000));
    }
    s.push_back(step_wait_owner("map or battle", [no_battle, invade](AppProbe& a) {
        if (a.screen() == Screen::Galactic) return !invade || *no_battle;
        return a.screen() == Screen::Battle || (a.screen() == Screen::BattleLoad && a.ui().load.ready());
    }, 300));
    s.push_back(step_load_begin());

    struct Soak {
        std::optional<std::chrono::steady_clock::time_point> from;
        int reported = -1;
        bool battle = false;
        std::optional<int> back;  // the second the battle was over
    };
    auto st = std::make_shared<Soak>();
    s.push_back(step_wait_owner("soak", [seconds, st](AppProbe& a) {
        const bool battle = a.screen() == Screen::Battle;
        if (!battle && a.screen() != Screen::Galactic) return false;
        const auto now = std::chrono::steady_clock::now();
        if (!st->from) st->from = now;
        const int t = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(now - *st->from).count());
        if (t / 5 != st->reported) {
            st->reported = t / 5;
            std::printf("soak: %d s, %s, frame %" PRIu64 ", clock %" PRIu64 ", units %zu, %s\n", t, screen_name(a.screen()),
                        a.frames(), a.game_clock(), a.battle_units().size(), memory_report().c_str());
            std::fflush(stdout);
        }
        st->battle = st->battle || battle;
        if (st->battle && !battle && !st->back) st->back = t;
        return t >= seconds || (st->back && t >= *st->back + 5);
    }, seconds + 600));
}

}  // namespace

void add_dedicated_steps(std::vector<ScriptStep>& s) {
    if (env_or_empty("ALAMO_SMOKE_BATTLE_SAVES") == "1") {
        add_battle_save_steps(s);
        return;
    }
    s.push_back(step_shot("game_smoke_dedicated_menu.png"));
    // ALAMO_SMOKE_SKIRMISH_MAP=<map file>, space or land: only that skirmish's load screen and start view, by eye.
    if (const std::string map = env_or_empty("ALAMO_SMOKE_SKIRMISH_MAP"); !map.empty()) {
        start_skirmish(s, map);
        s.push_back(step_shot("game_smoke_dedicated_skirmish_start.png"));
        return;
    }
    if (const std::string soak = env_or_empty("ALAMO_SMOKE_SOAK"); !soak.empty()) {
        const std::string saves = env_or_empty("ALAMO_SMOKE_SOAK_SAVE");
        for (size_t at = 0, end = 0; end != std::string::npos; at = end + 1) {
            end = saves.find(',', at);
            add_soak_steps(s, std::atoi(soak.c_str()), saves.substr(at, end - at));
        }
        return;
    }
    // 1. the campaign, started as the custom staging dialog's Play does.
    s.push_back(step_start_campaign());
    if (add_story_mission_shots(s)) return;  // #2235: a story's battle, its load screen first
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
    quit_skirmish(s);
    // 7. no Quit: the run ends with a dedicated session live (App::shutdown stops its owner).
    load_the_save(s, "from the skirmish setup", saved_tick);
}

}  // namespace alamo_game_app::script
