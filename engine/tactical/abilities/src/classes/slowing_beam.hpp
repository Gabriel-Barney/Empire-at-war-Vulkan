// Tractor_Beam_Attack and Concentrate_Fire_Attack: the target is slowed while the effect is applied.
#pragma once
#include "alamo/tactical/abilities/class_host.hpp"

namespace alamo::tactical::abilities {

struct ClassCall;
struct ClassParse;

struct SlowingFields {
    float speed_decrease = 0.0f;   // Target_Speed_Decrease_Percent
    float damage_increase = 0.0f;  // Target_Damage_Increase_Percent (no reader, 3.5)
};

void slow_target(ClassCall& c, ObjectId target, float amount);  // a permanent MaxSpeed entry keyed by the user and its type
void release_target(ClassCall& c);
void slowing_parse(const ClassParse& p, SpecialAbilityDesc& s);

}  // namespace alamo::tactical::abilities
