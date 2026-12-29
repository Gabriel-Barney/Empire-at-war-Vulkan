#pragma once
#include "waves.hpp"

namespace alamo::tactical::abilities {

struct ForceConfuseFields {
    WaveFields wave;            // Confuse_Range, Confuse_Travel_Time_In_Secs
    float confuse_secs = 0.0f;  // Confuse_Time_In_Secs
};

}  // namespace alamo::tactical::abilities
