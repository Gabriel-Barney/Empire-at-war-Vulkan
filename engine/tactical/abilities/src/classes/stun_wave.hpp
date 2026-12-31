#pragma once
#include "waves.hpp"

namespace alamo::tactical::abilities {

struct StunWaveFields {
    WaveFields wave;         // Stun_Range, Stun_Travel_Time_In_Secs
    float stun_secs = 0.0f;  // Stun_Time_In_Secs
};

}  // namespace alamo::tactical::abilities
