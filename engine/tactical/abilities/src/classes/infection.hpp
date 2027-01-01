#pragma once
#include <cstdint>

#include "toss.hpp"

namespace alamo::tactical::abilities {

struct InfectionFields {
    float distance_to_infect = 0.0f;  // Distance_To_Infect
    float seconds_to_infect = 0.0f;   // Seconds_To_Infect
    float duration_secs = 0.0f;       // Duration_Of_Infection
    float damage_per_second = 0.0f;
    // Infection_CategoryMask (CU8F_T04_T06_RE §3.5 [H]): the spread's victim filter only (candidate type
    // CategoryMask & mask != 0; 0 = nothing catches it by proximity); a direct Causes_Infection hit is not filtered.
    uint64_t categories = 0;
    TossFields toss{};
};

}  // namespace alamo::tactical::abilities
