#pragma once
#include "melee.hpp"

namespace alamo::tactical::abilities {

struct ArcSweepFields {
    MeleeFields attack;
    float width = 0.0f;                        // Arc_Width_In_Degrees
    float min_range = 0.0f, max_range = 0.0f;  // Arc_Min_Range / Arc_Max_Range
    float sweep_secs = 0.0f;                   // Damage_Sweep_Time_In_Secs
    bool right_to_left = false;                // Apply_Damage_Right_To_Left
    int32_t anim_variant = 0;                  // Attack_Animation_Subindex (+0x198): the explicit variant of the attack clip
    int32_t first_damage_frame = 0;            // Begin_Applying_Damage_Frame
};

}  // namespace alamo::tactical::abilities
