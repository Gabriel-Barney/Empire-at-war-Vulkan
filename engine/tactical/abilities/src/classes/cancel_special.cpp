// Cancel_Special_Ability (CU8F_T01_T02_T07_RE §1.2): the target's special abilities are off until the effect ends.
#include <algorithm>
#include <utility>
#include <vector>

#include "../class_rules.hpp"

namespace alamo::tactical::abilities {
namespace {

// 0x6f4060: the target has a SAP and is not friendly (enemy or neutral; self and allies refused). No range or type filter.
// [port] "has a SAP" = an object of this system that is not dead. "friendly" is 0x39a2c0 (relation 0, `friendly`), so a
// neutral target is accepted.
bool accepts(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc&, ObjectId target, uint32_t) {
    const AbilityObject* t = h.obj(target);
    return t && !t->dead && !h.friendly(user.owner, t->owner);
}

// 0x6f3fc0: its own accepts-target first (refused: nothing), then SAP_Disable_All on the TARGET's manager, Begin_Effect (the
// target joins the user's register: sp.victims) and the activation presentation (EffectOn).
bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!accepts(h, o, s, target, frame)) return false;
    h.start_behavior(target, UnitBehavior::AbilitiesDisabled, 0.0f, frame);
    if (std::find(sp.victims.begin(), sp.victims.end(), target) == sp.victims.end()) sp.victims.push_back(target);
    sp.applied = 1;
    sp.target = target;
    h.event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
    return true;
}

// 0x6f40c0: SAP_Enable_All on each disabled target, then End_Effect
void remove(ClassCall& c) {
    const std::vector<ObjectId> disabled = std::exchange(c.sp.victims, {});
    for (const ObjectId t : disabled) c.h.end_behavior(t, UnitBehavior::AbilitiesDisabled, c.frame);
    clear_effect(c.sp);
}

}  // namespace

const ClassRules kCancelSpecialRules{.accepts = accepts, .apply = apply, .remove = remove, .service_frames = 0};

}  // namespace alamo::tactical::abilities
