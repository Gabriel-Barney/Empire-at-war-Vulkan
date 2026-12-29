// Summon and Radioactive_Contaminate: the user stops and holds, and one object appears at the target point after a delay.
#pragma once
#include "../class_parse.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

struct DelayedCreationFields {
    float delay_secs = 0.0f;  // Creation_Delay_In_Seconds / Spray_Time_In_Secs
};

// `clip`: the user's one-shot, -1 = none.
bool creation_apply(ClassCall& c, ObjectId target, uint8_t recharges, int32_t clip);
void creation_update(ClassCall& c);
void creation_parse(const ClassParse& p, SpecialAbilityDesc& s);

}  // namespace alamo::tactical::abilities
