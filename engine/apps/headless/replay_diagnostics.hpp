#pragma once

#include <functional>
#include "save_run.hpp"
#include "alamo/core/visual_log.hpp"

bool valid_diagnostic_paths(const SaveRunOptions& opt);
alamo::visual_log::Settings replay_settings(const BattleFlags& flags);

// Build one side from its starting state. Re-entered only to diagnose a mismatch.
using StartSession = std::function<std::unique_ptr<LoadedSession>(bool right, std::string& err)>;
int compare_sessions(const SaveRunOptions& opt, const StartSession& start);
