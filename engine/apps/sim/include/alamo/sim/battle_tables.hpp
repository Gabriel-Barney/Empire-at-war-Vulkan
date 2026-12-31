#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "alamo/sim/battle_catalog.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_data.hpp"

namespace alamo::sim {

struct UnitVisuals {
    std::vector<int32_t> hit, shield_hit;  // Damage_Hit_Particles / Shield_Hit_Particles (TypeIndex, -1 unknown)
    std::vector<int32_t> death_explosions; // Death_Explosions
    std::string smoke;                     // Damaged_Smoke_Asset_Name (render attachment, not an object)
    int32_t particle_lifetime = 0;         // not used for units
};

// Per-battle tables (S10-int). Index spaces: units / abilities.objects = the build order of the unit types,
// projectiles / hardpoints = CombatData's.
struct BattleTables {
    tactical::combat::CombatData combat;
    tactical::abilities::AbilityData abilities;  // objects[i] describes the same type as combat.units[i]
    std::vector<UnitVisuals> units;
    std::vector<ProjectileVisuals> projectiles;
    struct HardpointEffects {
        std::array<std::string, 2> fire_bones;
        std::string fire_sfx;
    };
    std::vector<HardpointEffects> hardpoint_effects;  // same indices as combat.hardpoints
    std::vector<std::string> diagnostics;                // ability XML parse notes
    // mcx4 tac2 (MCX4_T10_RE_ANSWERS §15 [H]): per abilities.specials entry, Battlefield_Modifier
    // Disable_Reinforcement_Vulnerability (+0x194, default false): while applied, the covered players' transport unload steps
    // skip Elevated_Vulnerability (TacticalBattle::reinforcement_vulnerability_disabled).
    std::vector<uint8_t> special_disable_reinforcement_vulnerability;
};

}  // namespace alamo::sim
