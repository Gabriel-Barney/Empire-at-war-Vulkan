#pragma once
#include <array>
#include <string>

#include "alamo/tactical/combat/modifiers.hpp"

namespace alamo::tactical::abilities {

struct CombatBonusFields {
    std::array<float, combat::kModListCount> bonus{};  // per list (ModList index), 0 = no entry (TACTICAL_COMBAT §4.3)
    std::string specific_faction;                      // Specific_Faction (+0x1a0) as written, "" = unset
};

}  // namespace alamo::tactical::abilities
