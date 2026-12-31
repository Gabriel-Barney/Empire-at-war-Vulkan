// Development-only capture recipes. Parse the entire program before executing any action.
#pragma once
#include <string_view>

#include "alamo/game/app_probe.hpp"

namespace alamo_game_app::script {

std::vector<ScriptStep> parse_ab_script(std::string_view text, std::string& error);
bool start_ab_script(const std::string& path, AppProbe& probe, SmokeDriver& driver);

}  // namespace alamo_game_app::script
