#pragma once
#include <cstdint>

namespace alamo::tactical::abilities {

struct ProximityMinesFields {
    int32_t count = 0;             // Number_Of_Mines
    float arm_secs = 0.0f;         // Activation_Time_In_Seconds
    float trigger_radius = 0.0f;   // Trigger_Radius
};

}  // namespace alamo::tactical::abilities
