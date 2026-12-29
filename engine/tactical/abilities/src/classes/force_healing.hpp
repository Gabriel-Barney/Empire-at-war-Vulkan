#pragma once
namespace alamo::tactical::abilities {

struct ForceHealingFields {
    float range = 0.0f;          // Heal_Range; 0 = the user heals itself
    float percent = 0.0f;        // Heal_Percent
    float amount = 0.0f;         // Heal_Amount; < 0 without Heal_Percent harms the enemies in range
    float interval_secs = 0.0f;  // Heal_Interval_In_Secs
    bool single_target = false;  // Single_Target_Heal: the one with the lowest health fraction
};

}  // namespace alamo::tactical::abilities
