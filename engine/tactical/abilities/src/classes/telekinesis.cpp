// Force_Telekinesis_Ability (TACTICAL_GAPS §2.3.4).
#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"
#include "grip.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimFtkAttack = 0x21, kAnimFtkRelease = 0x23;  // §4.14: begin / hold / release clips

// 0x6fe400: also TELEKINESIS_TARGET (obj +0x362). The not-already-affected test is in the apply (0x6fe1b0).
bool accepts(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame) {
    return accepts_paired_enemy(h, user, s, target, frame) &&
           h.combat().data().units[h.combat().desc_index(target)].telekinesis_target;
}

void remove(ClassCall& c) { grip_release(c, kAnimFtkRelease); }

bool apply(ClassCall& c, ObjectId target, int32_t) {
    if (!c.h.alive_unit(target)) return false;
    if (c.sp.applied) remove(c);  // the previous effect (plays the release clip); no animation gate
    // 0x6fe1b0 refuses a target its TELEKINESIS_TARGET behaviour already holds (0x63efa0)
    if (c.h.target_affected(target, SpecialClass::Telekinesis, c.o.id) || !grip_allowed(c, target)) return false;
    grip_start(c, target, kAnimFtkAttack, kForceTelekinesis);
    return true;
}

void update(ClassCall& c) { grip_update(c, c.h.config().telekinesis_transition_time); }

bool keeps_busy(const ClassHost&, const SpecialAbilityDesc&, const SpecialState&, int32_t clip) {
    return clip >= kAnimFtkAttack && clip <= kAnimFtkRelease;
}

}  // namespace

const ClassRules kTelekinesisRules{.accepts = accepts, .apply = apply, .update = update, .remove = remove, .parse = grip_parse,
                                   .keeps_busy = keeps_busy, .services_per_second = 10};

}  // namespace alamo::tactical::abilities
