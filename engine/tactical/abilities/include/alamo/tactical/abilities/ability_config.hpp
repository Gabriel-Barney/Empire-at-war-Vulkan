// The constants and switches one battle's ability system runs with.
#pragma once
#include <cstdint>

#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/combat/formulas.hpp"

namespace alamo::tactical::abilities {

struct AbilityConfig {
    GameMode mode = GameMode::Space;
    bool skirmish = true;                       // Skirmish_Automatic styles; black-market gate passes
    uint32_t fps = combat::kDefaultFps;
    float nebula_ability_disable_time = 5.0f;   // GameConstants Nebula_Ability_Disable_Time
    float force_ability_disable_time = 0.0f;    // Force_Ability_Disable_Time
    float ion_storm_shield_disable_time = 5.0f; // Ion_Storm_Shield_Disable_Time
    int32_t max_remote_bombs_per_player = 20;   // Max_Remote_Bombs_Per_Player (GC +0x12138; FoC 20)
    // trl2 t03 (TACTICAL_GAPS §2.3.4): the EARTHQUAKE_TARGET / TELEKINESIS_TARGET ramp-in time in seconds, GameConstants
    // Earthquake_Transition_Time (+0x2d8, FoC 2.0) / Telekinesis_Transition_Time (+0x2c4, FoC 0.75); no damage before it.
    float earthquake_transition_time = 2.0f;
    float telekinesis_transition_time = 0.75f;
    float stealth_detection_time = 0.0f;        // GameConstants +0x12094 (not in vanilla XML) [L]
    float stealth_fire_fade = 0.3f;             // break on firing (0x3a06a0)
    uint64_t corvette_category = 0;             // CategoryMask bit of "Corvette" (tractor x2 rule)
    bool abilities_enabled = true;              // global abilities-off flag (0x37c270)
};

}  // namespace alamo::tactical::abilities
