// Saber_Throw_Ability (CU8F_T01_T02_T07_RE §2.7): the host throws the Saber_Name projectile and flies it (AbilityEventKind::
// Unhandled with value 1, AbilitySystem::saber_params).
#include "saber_throw.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.range_ok(o, s, target)) return false;
    h.start_recharge(o, kSaberThrow);
    // cu8k t01 (§2.7 item 1): a saber throw records the target point at the apply (0x398440: position +
    // Ranged_Target_Z_Adjust); the host throws the projectile kSaberThrowDelay frames later (SWORD_THROW past its half) and
    // runs the thrower's SWORD_CONTROL / SWORD_CATCH machine from it (TacticalBattle saber service).
    h.event(AbilityEventKind::Unhandled, sp.trigger, o.id, target, frame);
    AbilityEvent& e = h.event_log().back();
    e.point = h.combat().target_point(target);
    e.value = 1;
    return true;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.projectile = p.projectile("Saber_Name");
    s.fields = SaberThrowFields{p.number("Catch_Dist")};
}

}  // namespace

// The accept does not read +0x3b4 (HERO_CLASH §5.2 table).
const ClassRules kSaberThrowRules{.accepts = accepts_enemy, .apply = apply, .parse = parse};

}  // namespace alamo::tactical::abilities
