#pragma once

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

struct BattleStoryState {
    struct ScriptUnitControl {
        bool no_fire = false, loco_suspended = false, cannot_die = false;
        bool limbo = false, capture_disabled = false;  // Set_In_Limbo; Disable_Capture (read through the capture service)
        float max_speed = -1.0f;  // < 0 = none
    };

    // OI follow-up t03: per bridge owner, registration order (not saved: the bridges' own state)
    std::vector<std::pair<const void*, std::function<bool(objects::ObjectId)>>> script_locks;
    // per bridge owner; script_ctl = the per-unit result of the current tick (index = units_), filled serially
    // by refresh_script_control() before the parallel readers (combat_sync, the speed service). Not saved.
    std::vector<std::pair<const void*, std::function<ScriptUnitControl(objects::ObjectId)>>> script_ctls;
    std::vector<ScriptUnitControl> script_ctl;
    bool despawning = false;  // ref2 t04 review: inside script_despawn (a TEAM container leaving with it is no loss)
    std::vector<uint8_t> retreat_off;                // per player, 1 = retreat disabled by the story
    std::vector<uint8_t> reinf_off;                  // per player, 1 = reinforcements disabled by the story
    float bombard_delay_override = 0.0f;             // BOMBARD_DELAY seconds
    uint32_t retreat_allowed_frame = 0;
};

}  // namespace alamo::sim
