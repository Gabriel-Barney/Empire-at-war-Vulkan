// Earthquake_Attack and Force_Telekinesis (TACTICAL_GAPS §2.3.4): the target is held, and once the ramp is over it takes the
// damage D at every interval, until it dies or leaves the range. [port] Serviced at the user's ability, not the target.
#pragma once
#include "../class_parse.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

struct GripFields {
    float chance = 1.0f;             // Activation_Chance
    float damage_amount = 0.0f;      // Damage_Amount
    float damage_percentage = 0.0f;  // Damage_Percentage of the target's maximum health and shield
    float interval_secs = 0.0f;      // Damage_Interval_In_Secs
};

// The apply's last gates: the user stands, the target is in range, one synced draw < Activation_Chance.
bool grip_allowed(ClassCall& c, ObjectId target);
// `clip`: the attack one-shot, whose hold clip follows (§4.14). `recharges`: the unit ability that recharges, 0 = none.
void grip_start(ClassCall& c, ObjectId target, int32_t clip, uint8_t recharges);
void grip_update(ClassCall& c, float ramp_secs);
void grip_release(ClassCall& c, int32_t clip);  // §4.14 remove: the release one-shot, then the idle loop
void grip_parse(const ClassParse& p, SpecialAbilityDesc& s);

}  // namespace alamo::tactical::abilities
