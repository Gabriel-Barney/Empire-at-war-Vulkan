// Repair_Ability (TACTICAL_GAPS §2.3.10): full health for a unit that is no enemy.
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"
#include "team_action.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimRepairing = 0x5b;

// [inferred]; 0x70ca40 pairing rule
bool accepts(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t) {
    return h.alive_unit(target) && !is_dummy(h, target) && h.not_enemy(user.owner, h.combat().owner(target)) &&
           h.target_filter(s, target) && h.combat().clash_allows(user.id, target);
}

bool apply(ClassCall& c, ObjectId target, int32_t) { return team_action_apply(c, target, kAnimRepairing, kTargetedRepair); }

void update(ClassCall& c) {
    if (c.frame < c.sp.next) return;
    combat::CombatSystem& cs = c.h.combat();
    if (cs.alive(c.sp.target)) cs.set_health(c.sp.target, cs.max_health(c.sp.target));  // [M] the repair effect
    team_action_end(c);
}

}  // namespace

const ClassRules kRepairRules{
    .accepts = accepts, .apply = apply, .update = update, .parse = team_action_parse, .actor = acting_member};

}  // namespace alamo::tactical::abilities
