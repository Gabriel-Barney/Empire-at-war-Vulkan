// #1858 (docs/MODS.md "Directed sweep"): one step of alamo_headless --sweep KIND --sweep-scripts. It spawns one object of
// a scripted type in a running battle through the battle's own script spawn, so its Lua_Script attaches through the
// session's object-script host exactly as a spawn's does (top level, Base_Definitions, the main thread), runs the battle
// through the first resume, a brief fight and a kill, then releases the script and records every object-script
// error raised meanwhile. The load report runs each script's main chunk alone, with no session; this step runs it in a
// session the game set up, the scoring script's GlobalValues included, so an ordering fault of the loader shows (#1855).
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace alamo::sim {

class SimHost;
class CampaignBattles;
struct SweepTarget;

struct ScriptSweepResult {
    std::string type, script;  // the type and its Lua_Script (named by the caller)
    bool created = false;      // the spawn made an object
    bool attached = false;     // that object holds its script (the script loaded)
    bool combat = false, damaged = false, killed = false, on_death = false;
    // Each distinct object-script error text raised while the object was fielded, as ObjectScriptHost::error_counts
    // keys it ("<script>: <stage>: <text>", object ids stripped), in text order. The scripts of what the object spawned
    // are included under their own names.
    std::vector<std::string> errors;
    std::string error;                // an exception thrown by the step (the battle may be unusable afterwards)
    std::vector<std::string> failed;  // created, lua, exception
};

// One step: `type` (an objects TypeIndex; `company`: spawned as a company, the scripted container) for `player` in the
// middle of the playable box, `frames` ticks, combat with a plain enemy, scripted damage and death, then every live
// unit of `player` and `enemy` removed and one more tick (the release's Flush_G / Base_Definitions). Never throws.
ScriptSweepResult sweep_script(SimHost& host, CampaignBattles& battles, uint32_t type, bool company, uint32_t frames,
                               const SweepTarget& opponent, std::span<const uint32_t> markers = {},
                               uint8_t player = 0, uint8_t enemy = 1);

}  // namespace alamo::sim
