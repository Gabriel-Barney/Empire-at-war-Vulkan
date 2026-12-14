// Smoke programs built by the game library.
#pragma once
#include <vector>

#include "alamo/game/app_probe.hpp"  // #154: the steps see the game only through AppProbe

namespace alamo_game_app::script {

// The steps of smoke `opt.smoke` (skirmish, land, campaign, saveload), built at start; `probe` is the running game
// (read at build time only for the campaign menu rows).
std::vector<ScriptStep> make_script(const SmokeOptions& opt, AppProbe& probe);

}  // namespace alamo_game_app::script
