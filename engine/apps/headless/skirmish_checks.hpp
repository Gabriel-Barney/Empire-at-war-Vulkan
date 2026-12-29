#pragma once
#include <string>

struct SkirmishChecks {
    std::string skirmish_result;
    bool expect_battle_end = false;  // --skirmish-ai: fail unless the battle ends with a winner before the frame limit
    bool expect_combat = false;  // --skirmish-ai: fail unless the AI issues orders and shots are fired
    bool expect_skirmish_base = false;  // --skirmish-ai foc-land (t50): fail unless both sides start with their pre-built base and fight
    bool fail_on_lua_errors = false;  // --skirmish-ai: fail on any tactical AI Lua error (foc-station always does)
    // --skirmish-ai --report-fielded: after the run, per slot player and unit type (objects with a locomotor)
    // the number fielded in the battle and the 2-D distance they walked, one "  fielded ..." line each (read-only, never hashed;
    // tools/parity outcome sweeps judge it with their "fielded" key).
    bool report_fielded = false;
    bool outcome_crc = false;
};
