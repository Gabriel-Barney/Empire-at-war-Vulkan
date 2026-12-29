// Hack_Ability (TACTICAL_GAPS §2.3.10): the target changes sides.
#include "../class_rules.hpp"
#include "class_tools.hpp"
#include "team_action.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimHacking = 0x5a;

bool apply(ClassCall& c, ObjectId target, int32_t) { return team_action_apply(c, target, kAnimHacking, kTargetedHack); }

void update(ClassCall& c) {
    if (c.frame < c.sp.next) return;
    if (c.h.alive_unit(c.sp.target))
        if (AbilityObject* t = c.h.obj(c.sp.target)) c.h.change_owner(*t, c.o.owner, c.frame);  // and its container's
    team_action_end(c);
}

}  // namespace

// 0x6fd610 (TACTICAL_COMBAT §5.4.1): enemy of the user's owner, the filter, a model, the pairing rule; no alive / kind / range
// test [port: "has a model" stands as a live, targetable combat unit].
const ClassRules kHackRules{
    .accepts = accepts_paired_enemy, .apply = apply, .update = update, .parse = team_action_parse, .actor = acting_member};

}  // namespace alamo::tactical::abilities
