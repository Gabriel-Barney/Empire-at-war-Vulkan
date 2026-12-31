#include "waves.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {

bool wave_accepts(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc&, ObjectId target, uint32_t) {
    return target == kNoObject || target == user.id || is_dummy(h, target) || h.alive_unit(target);
}

void wave_reach(const ClassCall& c, float radius, std::vector<ObjectId>& out) {
    const combat::CombatSystem& cs = c.h.combat();
    const Vec3 me = c.h.position(c.o);
    out.clear();
    for (size_t i = 0; i < cs.unit_count(); ++i) {
        const ObjectId u = cs.unit_id_at(i);
        if (!c.h.alive_unit(u) || !c.h.enemy(c.o.owner, cs.owner(u))) continue;
        if (cs.flags(u) & (combat::kUnitGarrisoned | combat::kUnitSkipTargeting)) continue;
        if (!c.h.target_filter(c.s, u)) continue;
        if (std::find(c.sp.victims.begin(), c.sp.victims.end(), u) != c.sp.victims.end()) continue;
        if (combat::distance_xy(me, cs.position(u)) > radius) continue;
        out.push_back(u);
    }
}

bool wave_apply(ClassCall& c, ObjectId target, const WaveFields& w, uint8_t recharges, float (*chance)(const ClassCall& c, float victims)) {
    auto& [h, o, sp, s, frame] = c;
    if (sp.applied) return true;  // "true at once when a wave runs"
    if (!h.direct_order() && target != kNoObject && target != o.id) {  // the auto-use pre-check
        if (h.alive_unit(target)) {
            const float d2 = combat::distance2_xy(h.position(o), h.combat().position(target));
            if (d2 < s.min_range * s.min_range || d2 > s.max_range * s.max_range) return false;
        }
        sp.victims.clear();
        wave_reach(c, w.range, h.scratch());
        if (h.scratch().empty()) return false;
        if (chance && !(h.draw_unit() < chance(c, static_cast<float>(h.scratch().size())))) return false;
    }
    sp.applied = 1;
    sp.victims.clear();
    sp.target = target;
    const auto step_secs = static_cast<float>(std::max(1, h.interval_of(s))) / static_cast<float>(h.config().fps);
    sp.value = w.travel_secs > 0.0f ? step_secs / w.travel_secs * w.range : w.range;
    sp.radius = sp.value;
    h.start_recharge(o, recharges);
    h.event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
    class_rules(s.cls)->update(c);  // the first ring
    return true;
}

void wave_grow(ClassCall& c, float range) {
    if (!(c.sp.radius < range)) c.h.remove_special(c.o, c.sp, c.frame);
    else c.sp.radius = std::min(range, c.sp.radius + c.sp.value);
}

}  // namespace alamo::tactical::abilities
