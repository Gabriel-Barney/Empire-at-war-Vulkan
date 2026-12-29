#pragma once
#include <cstdint>
#include <vector>

namespace alamo::tactical::abilities {

struct GarrisonUpgradeFields {
    // Additional_Garrison_Units (+0x188, count +0x190) as host TypeIndex values, list order, a repeated name repeated.
    // [port] Unknown names are dropped (retail stores what its type lookup gives).
    std::vector<int32_t> types;
    bool all_allies = false;  // Apply_To_All_Allies (+0x178)
};

}  // namespace alamo::tactical::abilities
