#pragma once
#include <string>
#include <string_view>

#include "alamo/tactical/abilities/class_host.hpp"

namespace alamo::tactical::abilities {

struct FlameThrowerFields {
    float damage_amount = 0.0f;        // over the fire time
    float damage_arc = 0.0f;           // Damage_Arc_In_Degrees
    float fire_delay_secs = 0.0f;      // Fire_Delay
    float fire_secs = 0.0f;            // Fire_Time_In_Secs
    float damage_delay_secs = 0.2f;    // Damage_Delay_In_Secs (ctor 0.2): the target is hit only after that much of the fire time
    std::string emitter_model;         // Flame_Emitter_Model_Name (+0x198), presentation only
};

// The emitter model of a user that has flamed and stopped; "" = none.
std::string_view spent_flame_emitter(const ClassHost& h, const AbilityObject& user);

}  // namespace alamo::tactical::abilities
