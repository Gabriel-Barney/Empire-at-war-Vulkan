#pragma once

namespace alamo::tactical::abilities {

struct ShieldFlareFields {
    float charge_secs = 0.0f;            // Charge_Up_Seconds
    float damage_radius = 0.0f;          // Damage_Radius
    float max_damage_per_victim = 0.0f;  // Max_Damage_Per_Victim, with a full shield
};

}  // namespace alamo::tactical::abilities
