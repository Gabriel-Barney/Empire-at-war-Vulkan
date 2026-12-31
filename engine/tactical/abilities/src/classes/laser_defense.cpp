// Laser_Defense_Ability (3.10): shoots down enemy projectiles near the user, one at a time.
#include "laser_defense.hpp"

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId, int32_t) {  // 0x7161b0 [H]
    auto& [h, o, sp, s, frame] = c;
    h.start_recharge(o, kLaserDefense);  // "recharge bookkeeping" [M]
    sp.frames = frames_of(class_fields<LaserDefenseFields>(s).defense_secs, h.config().fps);
    sp.cooldown = 0;
    sp.applied = 1;
    sp.target = o.id;
    h.event(AbilityEventKind::EffectOn, kLaserDefense, o.id, kNoObject, frame);
    return true;
}

// 0x716230: first enemy projectile of a targeted category that flew far enough and is
// within Protection_Radius (3D) is destroyed; serial order (= creation order).
void zap(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<LaserDefenseFields>(s);
    combat::CombatSystem& cs = h.combat();
    const Vec3 at = h.position(o);
    const size_t count = cs.projectile_count();
    for (size_t i = 0; i < count; ++i) {
        const combat::ProjectileView v = cs.projectile(i);
        if (!v.alive || !h.enemy(o.owner, v.owner)) continue;
        if (!(f.targeted_categories & (1u << static_cast<uint32_t>(v.category)))) continue;
        if (!(v.travelled > f.min_travelled)) continue;
        if (combat::distance3(v.pos, at) > f.protection_radius) continue;
        cs.detonate_projectile(i, frame);
        h.event(AbilityEventKind::Zap, kLaserDefense, o.id, v.shooter, frame);
        return;
    }
}

void update(ClassCall& c) {  // 0x716730
    auto& [h, o, sp, s, frame] = c;
    if (sp.cooldown <= 0) {
        zap(c);
        sp.cooldown = frames_of(class_fields<LaserDefenseFields>(s).zap_recharge_secs, h.config().fps);
    } else {
        sp.cooldown = dec_wrap(sp.cooldown);
    }
    sp.frames = dec_wrap(sp.frames);
    if (sp.frames <= 0) h.remove_special(o, sp, frame);
}

void remove(ClassCall& c) { c.sp.frames = 0; }

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = LaserDefenseFields{p.number("Defense_Duration_In_Secs"), p.number("Protection_Radius"), p.number("Recharge_Time_In_Secs"),
                                  p.number("Projectile_Dist_Travelled"), parse_projectile_categories(p.e.text("Projectile_Types_Targeted"))};
}

}  // namespace

const ClassRules kLaserDefenseRules{.apply = apply, .update = update, .remove = remove, .parse = parse, .automatic = true};

}  // namespace alamo::tactical::abilities
