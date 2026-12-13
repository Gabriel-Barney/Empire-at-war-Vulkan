#pragma once

#include <cstdint>
#include <vector>

#include "alamo/core/galaxy.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/movement/movement_system.hpp"

namespace alamo::sim {

struct BattleEvents {
    struct OiRespawn {
        uint32_t due = 0;
        int32_t type = -1, owner = -1;
        Vec3 pos{}, facing{1.0f, 0.0f, 0.0f};
    };

    struct CombatEventMarks {
        uint32_t hardpoints = 0, deaths = 0, survivors = 0;
    };

    CombatEventMarks consumed;
    // --- OI tactical: crush (MOVEMENT.md 5.5): the movement tick's CrushEvents, applied as Take_Damage at combat phase
    //     D start (BattleHooks::before_units) so the deaths are reported by this tick's combat. ---
    std::vector<tactical::movement::CrushEvent> oi_crush;
    std::vector<tactical::abilities::AbilityAnimPlay> oi_anim_plays;  // scratch
    std::vector<OiRespawn> oi_respawns;  // event order
    uint64_t oi_global_frame = 0;  // the host frame of the current tick (animation time base for ability spawns)
};

}  // namespace alamo::sim
