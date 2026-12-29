// Hack and Repair (TACTICAL_GAPS §2.3.10): the user, or a member of its team, plays its clip at the target; the class's effect
// comes at the end of the clip.
#pragma once
#include "alamo/tactical/abilities/class_host.hpp"

namespace alamo::tactical::abilities {

struct ClassCall;
struct ClassParse;

struct TeamActionFields {
    int32_t member_type = -1;  // Team_Member_With_Ability (host TypeIndex, -1 none): acts for a user inside a team
};

// `clip`: the acting unit's one-shot.
bool team_action_apply(ClassCall& c, ObjectId target, int32_t clip, uint8_t recharges);
void team_action_end(ClassCall& c);  // the user is released, then the ability ends
ObjectId acting_member(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s);
void team_action_parse(const ClassParse& p, SpecialAbilityDesc& s);

}  // namespace alamo::tactical::abilities
