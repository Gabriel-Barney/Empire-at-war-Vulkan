#include "class_tools.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

bool drain_shield(ClassHost& h, ObjectId target, float per_second) {
    const float left = h.combat().shield(target) - per_second / static_cast<float>(h.config().fps);
    h.combat().set_shield(target, left > 0.0f ? left : 0.0f);
    return left > 0.0f;
}

bool still_on_target(const ClassCall& c, uint8_t t) {
    const AbilityObject* target = c.h.obj(c.sp.target);
    return c.h.active_state(c.o, t) && c.h.can(c.o, t, false, true, c.frame) && c.h.alive_unit(c.sp.target) &&
           c.h.in_range(c.o, c.s, c.sp.target) && !(target && c.h.in_nebula_lockout(*target, c.frame));
}

Vec3 facing_of(const ClassHost& h, const AbilityObject& o) {
    return o.combat_unit ? h.combat().facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
}

bool facing_target(const ClassHost& h, const AbilityObject& o, ObjectId target, float deg) {
    return !o.combat_unit || facing_within(h.combat().facing(o.id), h.position(o), h.combat().position(target), deg);
}

bool is_dummy(const ClassHost& h, ObjectId target) {
    return target != kNoObject && h.combat().has_unit(target) && (h.combat().flags(target) & combat::kUnitSkipTargeting);
}

bool accepts_enemy(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t) {
    return h.alive_unit(target) && !is_dummy(h, target) && h.enemy(user.owner, h.combat().owner(target)) && h.target_filter(s, target);
}

bool accepts_paired_unit(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t) {
    return h.alive_unit(target) && h.enemy(user.owner, h.combat().owner(target)) && h.target_filter(s, target) &&
           h.combat().clash_allows(user.id, target);
}

bool accepts_paired_enemy(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target,
                          uint32_t frame) {
    return accepts_enemy(h, user, s, target, frame) && h.combat().clash_allows(user.id, target);
}

bool accepts_point(const ClassHost& h, const AbilityObject&, const SpecialAbilityDesc&, ObjectId target, uint32_t) {
    return target == kNoObject || is_dummy(h, target) || h.alive_unit(target);
}

bool accepts_self(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc&, ObjectId target, uint32_t) {
    return target == kNoObject || target == user.id || is_dummy(h, target);
}

}  // namespace alamo::tactical::abilities
