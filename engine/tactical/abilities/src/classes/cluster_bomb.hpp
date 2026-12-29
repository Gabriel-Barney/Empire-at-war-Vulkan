#pragma once
#include <cstdint>

namespace alamo::tactical::abilities {

struct ClusterBombFields {
    int32_t count = 0;       // Number_Of_Bombs; 0 = 12
    float fuse_secs = 0.0f;  // Detonation_Time_In_Secs
};

}  // namespace alamo::tactical::abilities
