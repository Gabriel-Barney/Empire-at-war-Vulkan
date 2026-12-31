#pragma once

namespace alamo::tactical::abilities {

struct BuzzDroidsFields {
    float activation_secs = 0.0f;  // Activation_Time_In_Seconds
    float damage_radius = 0.0f;    // Damage_Radius, less than Chase_Radius
    float chase_radius = 0.0f;     // Chase_Radius
    float own_damage_per_second = 0.0f, enemy_damage_per_second = 0.0f;  // negative ones read as 0
};

}  // namespace alamo::tactical::abilities
