// Arc_Sweep_Attack_Ability (TACTICAL_GAPS §2.3.8): the blow sweeps an arc in front of the user and hits what it passes.
#include "arc_sweep.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

// Signed XY bearing (degrees, -180..180) of p relative to the unit's facing.
float bearing_deg(Vec3 f, Vec3 from, Vec3 p) {
    const float a = dmath::atan2(p.y - from.y, p.x - from.x) - dmath::atan2(f.y, f.x);
    float d = a / kDegToRad;
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    return d;
}

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<ArcSweepFields>(s);
    if (!h.alive_unit(target) || h.moving(o) || melee_running(c) || !h.range_ok(o, s, target)) return false;
    if (!facing_target(h, o, target, 15.0f) || !melee_chance(c, f.attack)) return false;
    melee_start(c, target, f.attack, static_cast<uint32_t>(std::max(0, f.anim_variant)));
    sp.radius = f.right_to_left ? 0.5f * f.width : -0.5f * f.width;  // sweep start angle
    return true;
}

// Damages the accepted objects in the slice [lo, hi] of the arc whose (2-D distance - radius) is in [Arc_Min, Arc_Max].
// False: the user died of it.
bool hit_slice(ClassCall& c, const ArcSweepFields& f, float lo, float hi) {
    combat::CombatSystem& cs = c.h.combat();
    const Vec3 me = c.h.position(c.o);
    const Vec3 facing = facing_of(c.h, c.o);
    for (size_t i = 0; i < cs.unit_count(); ++i) {
        const ObjectId u = cs.unit_id_at(i);
        if (!accepts_paired_enemy(c.h, c.o, c.s, u, c.frame)) continue;
        if (std::find(c.sp.victims.begin(), c.sp.victims.end(), u) != c.sp.victims.end()) continue;
        const Vec3 at = cs.position(u);
        const float d = combat::distance_xy(me, at) - cs.data().units[cs.desc_index(u)].radius;
        if (d > 1.5f * f.max_range || d < f.min_range || d > f.max_range) continue;
        const float b = bearing_deg(facing, me, at);
        if (b < lo || b > hi) continue;
        c.sp.victims.push_back(u);
        melee_hit(c, f.attack, u, melee_damage(c, f.attack, u));
        if (c.o.dead) return false;
    }
    return true;
}

void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<ArcSweepFields>(s);
    const MeleeClip clip = melee_clip(c, f.attack, f.anim_variant, false);
    if (clip.replaced) return;
    if (sp.phase == 1) {  // swept: held until the animation end
        if (clip.over) h.remove_special(o, sp, frame);
        return;
    }
    // From Begin_Applying_Damage_Frame each update takes its slice of the arc.
    if (clip.at < static_cast<float>(f.first_damage_frame)) return;
    const float step = f.sweep_secs > 0.0f ? static_cast<float>(std::max(1, h.interval_of(s))) * (f.width / f.sweep_secs) /
                                                 static_cast<float>(h.config().fps) * f.attack.anim_speedup
                                           : f.width;
    const float next = f.right_to_left ? sp.radius - step : sp.radius + step;
    if (!hit_slice(c, f, std::min(sp.radius, next), std::max(sp.radius, next))) return;
    sp.radius = next;
    if (std::abs(next) >= 0.5f * f.width || step <= 0.0f) {
        sp.phase = 1;
        if (clip.over) h.remove_special(o, sp, frame);
    }
}

bool keeps_busy(const ClassHost&, const SpecialAbilityDesc&, const SpecialState& sp, int32_t) { return sp.applied != 0; }

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = ArcSweepFields{melee_fields(p),
                              p.number("Arc_Width_In_Degrees"),
                              p.number("Arc_Min_Range"),
                              p.number("Arc_Max_Range"),
                              p.number("Damage_Sweep_Time_In_Secs"),
                              p.flag("Apply_Damage_Right_To_Left"),
                              p.anim_variant(),
                              p.e.int_or("Begin_Applying_Damage_Frame", 0)};
}

}  // namespace

const ClassRules kArcSweepRules{.accepts = accepts_paired_enemy, .apply = apply, .update = update, .parse = parse,
                                .keeps_busy = keeps_busy, .watches_shot_clips = true};

}  // namespace alamo::tactical::abilities
