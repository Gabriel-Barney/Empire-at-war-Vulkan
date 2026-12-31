// Drain_Life_Ability (TACTICAL_GAPS §2.3.10): the victims lose health every frame for the duration.
#include "drain_life.hpp"

#include <algorithm>

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<DrainLifeFields>(s);
    if (!h.alive_unit(target) || !h.range_ok(o, s, target)) return false;
    if (f.charging_secs > 0.0f && combat::distance_xy(h.position(o), h.combat().position(target)) > f.victims.radius) return false;
    collect_victims(c, f.victims, target, sp.victims);
    h.stop_order(o.id, frame, kStopHold);  // stop-and-hold 0x3a9880 (0x71ae72, CU8K_T02_T06_RE §2)
    sp.applied = 1;
    sp.target = target;
    sp.counter = frames_of(f.duration_secs, h.config().fps);
    h.start_recharge(o, kDrainLife);
    h.event(AbilityEventKind::EffectOn, kDrainLife, o.id, target, frame);
    return true;
}

void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    combat::CombatSystem& cs = h.combat();
    const auto& f = class_fields<DrainLifeFields>(s);
    const Vec3 me = h.position(o);
    sp.counter = dec_wrap(sp.counter);
    const float per = f.damage_per_second / static_cast<float>(h.config().fps);
    const bool charging = f.charging_secs > 0.0f;
    bool any = false;
    for (const ObjectId v : sp.victims) {
        if (!h.alive_unit(v)) continue;
        if (charging && combat::distance_xy(me, cs.position(v)) > f.victims.radius) {
            sp.counter = 0;
            break;
        }
        any = true;
        combat::DamageRequest r;
        r.victim = v;
        r.amount = per;
        r.kind = charging ? kKind4 : kKind16;
        r.source = o.id;
        cs.take_damage(r, frame);
        if (o.dead) return;
        if (f.heals_user && o.combat_unit) {
            const float mh = cs.max_health(o.id);
            if (cs.health(o.id) < mh) cs.set_health(o.id, std::min(mh, cs.health(o.id) + per));
        }
    }
    if (sp.counter <= 0 || !any) h.remove_special(o, sp, frame);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = DrainLifeFields{{p.max_targets(), p.targets_radius()}, p.damage_per_second(), p.duration(), p.flag("Should_Heal"), p.charging_time()};
    s.look.drain_effect = p.text("Drain_Effect_Name");
    s.look.drain_source_bone = p.text("Drain_Source_Bone_Name");
    s.look.drain_target_bone = p.text("Drain_Target_Bone_Name");
}

}  // namespace

// The accept does not read +0x3b4 (HERO_CLASH §5.2 table).
const ClassRules kDrainLifeRules{.accepts = accepts_enemy, .apply = apply, .update = update, .parse = parse};

}  // namespace alamo::tactical::abilities
