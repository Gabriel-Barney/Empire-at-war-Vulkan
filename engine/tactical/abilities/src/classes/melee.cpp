#include "melee.hpp"

#include <algorithm>

#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {

MeleeFields melee_fields(const ClassParse& p) {
    return {p.activation_chance().value, p.text("Attack_Animation"), p.number("Attack_Animation_Speedup", 1.0f),
            p.number("Damage_Amount"), p.number("Damage_Percentage"), p.damage_type()};
}

bool melee_running(const ClassCall& c) {
    if (c.h.applied(c.o, c.s.cls)) return true;
    const AnimView v = c.h.anim_before(c.o, c.frame);
    return v.type == kAnimAttack && !v.finished;
}

bool melee_chance(ClassCall& c, const MeleeFields& m) { return m.chance > 0.0f && c.h.draw_unit() <= m.chance; }

void melee_start(ClassCall& c, ObjectId target, const MeleeFields& m, uint32_t variant) {
    auto& [h, o, sp, s, frame] = c;
    h.stop_order(o.id, frame);
    sp.applied = 1;
    sp.target = target;
    sp.next = frame;  // animation start
    sp.phase = 0;
    sp.radius = -0.0f;  // hashed: a sweep of no width
    sp.victims.clear();
    sp.cooldown = static_cast<int32_t>(h.play_anim(o, -1, m.attack_anim, variant, false, m.anim_speedup, kAnimIdle, frame, 0.2f));
    h.event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
}

MeleeClip melee_clip(ClassCall& c, const MeleeFields& m, int32_t variant, bool idle) {
    auto& [h, o, sp, s, frame] = c;
    const ClipTiming ct = h.clip_timing(o.id, -1, m.attack_anim, static_cast<uint32_t>(std::max(0, variant)));
    const int32_t type = h.anim_type_of(m.attack_anim);
    if (type >= 0 && ct.count > 0.0f && (o.anim_type != type || o.anim_start != sp.next)) {
        if (idle && !o.dead) {
            AbilityAnimPlay p;
            p.id = o.id;
            p.type = kAbilityPlayDefaultIdle;
            p.frame = frame;
            h.clip_plays().push_back(p);
        }
        h.remove_special(o, sp, frame);
        return {.replaced = true, .over = true, .at = 0.0f};
    }
    const float at = static_cast<float>(frame - sp.next) * ct.rate * m.anim_speedup;
    return {.replaced = false, .over = ct.count <= 0.0f || at >= ct.end, .at = at};
}

void melee_hit(ClassCall& c, const MeleeFields& m, ObjectId victim, float amount) {
    combat::DamageRequest r;
    r.victim = victim;
    r.amount = amount;
    r.damage_type = m.damage_type;
    r.source = c.o.id;
    c.h.combat().take_damage(r, c.frame);
}

float melee_damage(const ClassCall& c, const MeleeFields& m, ObjectId victim) {
    return c.h.max_health_and_shield(victim) * m.damage_percentage + m.damage_amount;
}

}  // namespace alamo::tactical::abilities
