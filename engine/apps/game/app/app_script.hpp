// alamo_game App: the scripted smoke steps shared by app_script.cpp (skirmish / land / campaign smokes) and
// app_script_saveload.cpp (the save / load menus smoke, --smoke saveload).
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "app_probe.hpp"  // #154: the steps see the game only through AppProbe

namespace alamo_game_app::script {

// A click as three frames: move, press, release (InputState: a click without a drag); true once done.
struct ClickState {
    int phase = 0;
};
bool click_at(ClickState& c, alamo::ui::InputFrame& f, int32_t x, int32_t y, alamo::ui::Button b, bool shift = false);
// Done once `cond` holds.
ScriptStep step_wait(std::string name, std::function<bool(AppProbe&)> cond, uint32_t timeout = 3600);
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
// Galactic: a human combat fleet ordered (selected, then right-click) at the nearest defended hostile planet.
ScriptStep step_galactic_attack();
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

// The steps of smoke `opt.smoke` (skirmish, land, campaign, saveload), built at start; `probe` is the running game
// (read at build time only for the campaign menu rows).
std::vector<ScriptStep> make_script(const Options& opt, AppProbe& probe);

}  // namespace alamo_game_app::script
