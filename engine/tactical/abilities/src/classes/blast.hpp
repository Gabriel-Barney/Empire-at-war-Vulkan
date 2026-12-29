#pragma once
#include "alamo/tactical/abilities/class_host.hpp"

namespace alamo::tactical::abilities {

struct BlastFields {
    float charge_secs = 0.0f;        // Charging_Time_In_Seconds / Charge_Up_Seconds
    float damage_multiplier = 1.0f;  // Damage_Multiplier (special +0x17c), on each charged shot
};

// The special-weapon state counter (SAP pack +0x394): > 0 charging, < 0 charged with that many shots left, 0 no Blast.
int32_t blast_counter(const ClassHost& h, const AbilityObject& user);
// Fire_At 0x3825b0 steps 1 / 4 for one shot of the user's hard point (null: a weapon of the unit itself). False: it may not fire.
bool blast_fire_gate(const ClassHost& h, const AbilityObject& user, const combat::HardpointDesc* hp, int32_t& projectile,
                     float& damage_scale);
void blast_shot_fired(ClassHost& h, AbilityObject& user, const combat::HardpointDesc* hp, uint32_t frame);

}  // namespace alamo::tactical::abilities
