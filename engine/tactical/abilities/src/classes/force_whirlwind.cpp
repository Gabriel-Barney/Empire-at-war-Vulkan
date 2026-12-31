// Force_Whirlwind_Ability (TACTICAL_GAPS §2.3.7): the wave damages and throws its victims.
#include "force_whirlwind.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimFwAttack = 0x1f;  // the victims

float chance(const ClassCall& c, float victims) {
    const ActivationChance& a = class_fields<ForceWhirlwindFields>(c.s).chance;
    return a.curve.empty() ? a.value : a.curve.eval(victims);
}

bool apply(ClassCall& c, ObjectId target, int32_t) {
    return wave_apply(c, target, class_fields<ForceWhirlwindFields>(c.s).wave, kForceWhirlwind, chance);
}

void strike(ClassCall& c, ObjectId victim) {
    combat::DamageRequest r;
    r.victim = victim;
    r.amount = class_fields<ForceWhirlwindFields>(c.s).damage;
    r.kind = kKind2;
    r.source = c.o.id;
    c.h.combat().take_damage(r, c.frame);
    // r3h t01 (TACTICAL_GAPS §2.3.7): the Whirlwind victim plays FW_Attack (0x1f). [port] 0xFFFF, blend 0,
    // one-shot, only when it survived (a killed victim plays its death).
    if (c.h.alive_unit(victim)) c.h.queue_play(victim, kAnimFwAttack, kDrawVariant, false, 0.0f, 1.0f, c.frame);
}

void update(ClassCall& c) { wave_step<strike>(c, class_fields<ForceWhirlwindFields>(c.s).wave); }

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = ForceWhirlwindFields{{p.damage_range(), p.travel_time()}, p.number("Damage_Amount"), p.activation_chance()};
}

}  // namespace

const ClassRules kForceWhirlwindRules{.accepts = wave_accepts, .apply = apply, .update = update, .parse = parse};

}  // namespace alamo::tactical::abilities
