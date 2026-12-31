#include "grip.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {

bool grip_allowed(ClassCall& c, ObjectId target) {
    return !c.h.moving(c.o) && c.h.range_ok(c.o, c.s, target) && c.h.draw_unit() < class_fields<GripFields>(c.s).chance;
}

void grip_start(ClassCall& c, ObjectId target, int32_t clip, uint8_t recharges) {
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<GripFields>(s);
    h.stop_order(o.id, frame);
    sp.applied = 1;
    sp.target = target;
    sp.value = h.max_health_and_shield(target) * f.damage_percentage + f.damage_amount;  // D
    // trl2 t03 (TACTICAL_GAPS §2.3.4): the target behaviour starts in state 1 (ramp in) at this frame; no damage
    // timer yet (`radius` holds the next damage time in seconds once state 2 starts, 0 = none).
    sp.phase = 1;
    sp.counter = static_cast<int32_t>(frame);
    sp.radius = 0.0f;
    if (recharges != 0) h.start_recharge(o, recharges);
    h.play_anim(o, clip, {}, kDrawVariant, false, 1.0f, kAnimHoldLoop, frame, 0.2f);
    h.event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
}

void grip_update(ClassCall& c, float ramp_secs) {  // the target behaviour (0x633330 / 0x63fa30 service)
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(sp.target) || !h.range_ok(o, s, sp.target)) {
        h.remove_special(o, sp, frame);
        return;
    }
    // trl2 t03 (TACTICAL_GAPS §2.3.4): times are float seconds, frame / FPS. State 1 ramps over the GameConstants
    // transition time; at ramp >= 1 (also a non-number: retail's maxss / comiss take that branch) state 2 starts
    // with the next damage time := now when D > 0. State 2 deals Take_Damage(kind 3, D) once the next damage time
    // (non-zero) is <= now and adds Damage_Interval_In_Secs to it.
    const auto fps = static_cast<float>(h.config().fps);
    const float now = static_cast<float>(frame) / fps;
    if (sp.phase == 1) {
        const float start = static_cast<float>(static_cast<uint32_t>(sp.counter)) / fps;
        const float ramp = (now - start) / ramp_secs;
        if (!(ramp < 1.0f)) {
            sp.phase = 2;
            if (sp.value > 0.0f) sp.radius = now;
        }
        return;
    }
    if (sp.radius <= now && sp.radius != 0.0f) {
        sp.radius = sp.radius + class_fields<GripFields>(s).interval_secs;
        combat::DamageRequest r;
        r.victim = sp.target;
        r.amount = sp.value;
        r.kind = kKind3;
        r.source = o.id;
        h.combat().take_damage(r, frame);
    }
}

void grip_release(ClassCall& c, int32_t clip) {
    c.h.play_anim(c.o, clip, {}, kDrawVariant, false, 1.0f, kAnimIdleLoop0, c.frame, 0.2f);
    clear_effect(c.sp);
}

void grip_parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = GripFields{p.activation_chance().value, p.number("Damage_Amount"), p.number("Damage_Percentage"),
                          p.number("Damage_Interval_In_Secs")};
}

}  // namespace alamo::tactical::abilities
