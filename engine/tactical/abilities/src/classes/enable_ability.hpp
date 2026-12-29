#pragma once
#include <cstdint>

namespace alamo::tactical::abilities {

struct EnableAbilityFields {
    uint32_t ability_name_crc = 0;  // Ability_Name / Special_Ability_Name
    bool all_allies = false;        // Apply_To_All_Allies
};

}  // namespace alamo::tactical::abilities
