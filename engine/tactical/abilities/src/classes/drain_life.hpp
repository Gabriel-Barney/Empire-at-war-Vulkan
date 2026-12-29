#pragma once
#include "victim_group.hpp"

namespace alamo::tactical::abilities {

struct DrainLifeFields {
    VictimGroup victims;
    float damage_per_second = 0.0f;
    float duration_secs = 0.0f;
    bool heals_user = false;  // Should_Heal: the user gains what each victim loses
    float charging_secs = 0.0f;  // Charging_Time_In_Seconds; > 0: the charging variant, which ends when a victim leaves the radius
};

}  // namespace alamo::tactical::abilities
