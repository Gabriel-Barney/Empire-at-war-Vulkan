#pragma once
#include "waves.hpp"

namespace alamo::tactical::abilities {

struct ForceWhirlwindFields {
    WaveFields wave;  // Damage_Range, Travel_Time_In_Secs
    float damage = 0.0f;
    ActivationChance chance;  // of an auto-use; the curve's argument is the victim count [M]
};

}  // namespace alamo::tactical::abilities
