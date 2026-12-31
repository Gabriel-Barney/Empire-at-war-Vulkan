// Earthquake_Attack_Ability (TACTICAL_GAPS §2.3.4).
#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"
#include "grip.hpp"
#include "stealth.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimFbAttack = 0x25, kAnimFbRelease = 0x27;  // §4.14: begin / hold / release clips

// 0x6f7510: also EARTHQUAKE_TARGET (obj +0x363) and a target the behaviour does not already hold (0x6331b0); the user's own
// effect counts too.
bool accepts(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame) {
    return accepts_paired_enemy(h, user, s, target, frame) &&
           h.combat().data().units[h.combat().desc_index(target)].earthquake_target &&
           !h.target_affected(target, SpecialClass::Earthquake, kNoObject);
}

void remove(ClassCall& c) { grip_release(c, kAnimFbRelease); }

bool apply(ClassCall& c, ObjectId target, int32_t) {
    if (!c.h.alive_unit(target)) return false;
    if (c.sp.applied) remove(c);  // the previous effect (plays the release clip)
    // §4.14: refused while the owner shows FB_Release (any phase; also the one the removal just started)
    if (c.h.anim_before(c.o, c.frame).type == kAnimFbRelease || !grip_allowed(c, target)) return false;
    if (c.o.stealthed) break_stealth(c.h, c.o, c.frame);  // also ends the owner's own Force_Cloak (stealth breaks, 0.3 s)
    grip_start(c, target, kAnimFbAttack, 0);
    return true;
}

void update(ClassCall& c) { grip_update(c, c.h.config().earthquake_transition_time); }

bool keeps_busy(const ClassHost&, const SpecialAbilityDesc&, const SpecialState&, int32_t clip) {
    return clip >= kAnimFbAttack && clip <= kAnimFbRelease;
}

}  // namespace

const ClassRules kEarthquakeRules{.accepts = accepts, .apply = apply, .update = update, .remove = remove, .parse = grip_parse,
                                  .keeps_busy = keeps_busy, .services_per_second = 10};

}  // namespace alamo::tactical::abilities
