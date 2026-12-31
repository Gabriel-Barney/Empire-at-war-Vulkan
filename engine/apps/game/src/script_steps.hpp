// Command builders shared by the smoke programs. Only app_script.hpp is needed by the host.
#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include "alamo/core/ascii.hpp"
#include "alamo/game/app_script.hpp"
#include "alamo/game/game_info.hpp"
#include "alamo/game/host_text.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_stats.hpp"
#include "alamo/ui/hotkeys.hpp"
#include "alamo/ui/orders.hpp"

namespace alamo_game_app {
using namespace alamo;
using namespace alamo::game;

// Clicks the battle load screen's Begin until the load screen is gone (app_script.cpp).
ScriptStep step_load_begin();
// #46: ALAMO_SMOKE_STORY_SHOTS: a story campaign's first mission in pictures. True when the steps were added (app_script.cpp).
bool add_story_mission_shots(std::vector<ScriptStep>& s);

namespace script {
// A click as three frames: move, press, release (InputState: a click without a drag); true once done.
struct ClickState {
    int phase = 0;
};
bool click_at(ClickState& c, alamo::ui::InputFrame& f, int32_t x, int32_t y, alamo::ui::Button b, bool shift = false);
// Done once `cond` holds.
ScriptStep step_wait(std::string name, std::function<bool(AppProbe&)> cond, uint32_t timeout = 3600);
// step_wait for what a dedicated sim owner does on the wall clock (ticks, saves, loads): fails the run after `seconds` of real
// time. step_wait's limit counts drawn frames, which a fast machine runs out of first (300 ticks are 10 s: 1800 frames at 180 fps).
ScriptStep step_wait_owner(std::string name, std::function<bool(AppProbe&)> cond, int seconds);
// A left click on a control of `dialog` once that dialog is the topmost one.
ScriptStep step_click_control(std::string dialog, std::string control);
// Selects list row `row` like a player: click the first row (selects + focuses the list), then Down until it is reached.
ScriptStep step_select_row(std::string dialog, std::string control, std::function<size_t(AppProbe&)> row);
// After a new campaign reaches the galactic map: closes the mission holocron it opens by itself (the summary holds the
// ticks), or does nothing when the campaign added no chapter.
void close_auto_holocron(std::vector<ScriptStep>& s);
// Clicks list row `row` itself (scrolled into view first), never another row on the way.
ScriptStep step_click_row(std::string dialog, std::string control, std::function<int32_t(AppProbe&)> row);
// A PNG of the next settled frame into --png-dir (the sim held meanwhile: presentation only).
ScriptStep step_shot(std::string file);
// Done once the session ran `n` more ticks.
ScriptStep step_ticks(std::string name, uint64_t n);
// A left click on a HUD component at the middle of its hit box, once no dialog is open (app_script_saveload.cpp).
ScriptStep step_click_hud(std::string component);
// One key press.
ScriptStep step_key(std::string name, uint16_t key);
// Galactic: a human combat fleet ordered (selected, then right-click) at the nearest defended hostile planet. `unit` asks for
// the fleet that holds a unit of this type and sends every fleet in orbit with it, `planet` asks for this target.
ScriptStep step_galactic_attack(std::string unit = {}, std::string planet = {});
// A hotkey slot pressed with its current binding (key + modifier from the HotkeyTable).
ScriptStep step_hotkey(std::string name, uint16_t slot);
// The battle camera jumps to the centre of the local player's movable units.
void camera_on_local_units(AppProbe& a);

// ALAMO_SMOKE_CAMERA=1 (app_script_camera.cpp, #1181 / #1182): Tactical 360 with chord orbit on from the battle's start,
// then the camera playtest steps (orbit, roll and level, grab-pan, wheel zoom and overview, radar footprints, follow,
// End / Home, the chord and the clicks around it, a focus loss mid-orbit); PNGs <prefix>_t360_*.png.
ScriptStep step_tactical360_on();
void add_camera_playtest_steps(std::vector<ScriptStep>& s, const std::string& prefix);

// --smoke saveload (app_script_saveload.cpp): the steps after the main menu is shown.
void add_saveload_steps(std::vector<ScriptStep>& s);
// #2286: the battle saves that smoke left in --saves-dir, loaded from the main menu in either thread mode.
void add_battle_save_steps(std::vector<ScriptStep>& s);
void add_dedicated_steps(std::vector<ScriptStep>& s);  // #2046: --smoke dedicated (app_script_dedicated.cpp)

bool staging_has_game_types(AppProbe& a);
ScriptStep step_select_game_type(int32_t type);
void add_holocron_day_steps(std::vector<ScriptStep>& s);
void add_pause_steps(std::vector<ScriptStep>& s, std::string shot = {});
ScriptStep step_encyclopedia(std::string name);
ScriptStep step_unit_tooltip(std::string file);
ScriptStep step_victory_screen(std::string file);
void add_fleet_group_steps(std::vector<ScriptStep>& s, const std::string& prefix);
void add_control_group_steps(std::vector<ScriptStep>& s);
void add_card_click_steps(std::vector<ScriptStep>& s);
// The buy screen: one unit of the first affordable row with `part` in its type's name (upper case), else of row 0.
void add_buy_steps(std::vector<ScriptStep>& s, std::string part);
ScriptStep step_skirmish_faction();
// #2176: the campaign staging dialog opens on the last playable faction, which can have no campaign in the selected set:
// picks the faction of the set's first campaign.
ScriptStep step_staging_faction();
ScriptStep step_select_all(std::shared_ptr<bool> none = nullptr);
ScriptStep step_attack_enemy(const std::shared_ptr<bool>& no_enemy, bool shift = false);
bool smoke_unit_moves(AppProbe& a, const std::string& type);
void gate_steps(std::vector<ScriptStep>& s, size_t from, const std::shared_ptr<bool>& skip);
void gate_battle_over(std::vector<ScriptStep>& s, size_t from);
ScriptStep step_move_ground(bool shift = false);
ScriptStep step_drag_box(std::string file);
ScriptStep step_combat(bool land);
ScriptStep step_voice_playtest(uint32_t frames);
ScriptStep step_reinforce();
ScriptStep step_reinforce_hover(std::string file);
ScriptStep step_ability_pick();
// ALAMO_SMOKE_BUILDER_ROW=N with a custom campaign that opens in a battle (#1841; --smoke campaign, or dedicated for the
// simulation's own thread): a builder with at least N options clicked in the world, its options in the command bar row, the
// first ones bought (up to 5) and hovered.
void add_builder_row_steps(std::vector<ScriptStep>& s, uint32_t options);
ScriptStep step_zoom_light(std::string file);
ScriptStep step_fleet_slots(std::string sel_file, std::string drag_file);
ScriptStep step_galactic_invade(std::shared_ptr<bool> skip);
ScriptStep answer_ai_attacks(ScriptStep inner);
ScriptStep step_galactic_move(bool drag);
}  // namespace script
}  // namespace alamo_game_app
