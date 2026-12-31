// Super_Laser_Ability (TACTICAL_GAPS §2.3.9, CU8F_T04_T06_RE §3.4): the user turns to the target, plays its attack clip and
// from Fire_Frame on damages it every frame while unit ability 55 counts down.
// SpecialState: phase 0 = clip not started (+0x301 = 0), 1 = clip running, 2 = fired (+0x300); counter = the TSW "facing on"
// (+0x54); cooldown = the clip's start frame; next = the end of Fire_Delay (SAP +0x304); frames = the continuation end (SAP
// +0x308, -1 none).
#include "super_laser.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

// 0x20acd0: the yaw of an XY direction in degrees, [0, 360); 0 when it is null.
float yaw_deg_of(float dx, float dy) {
    if (dx == 0.0f && dy == 0.0f) return 0.0f;
    float a = dmath::atan2(dy, dx) * (180.0f / dmath::kPiF);
    if (a < 0.0f) a += 360.0f;
    if (a >= 360.0f) a -= 360.0f;
    return a;
}

// 0x20af60's difference: wrapped to (-180, 180] (inputs in [0, 360)).
float wrap_deg(float d) {
    if (d > 180.0f) d -= 360.0f;
    if (d <= -180.0f) d += 360.0f;
    return d;
}

// TSW facing step 0x42b4e0 -> Turn_Toward 0x3abe40: yaw only, the error wrapped to (-180, 180] and clamped to +-rate degrees
// per step; rate <= 0 = the type's turn rate (0x372560: Max_Rate_Of_Turn x the mode multiplier). [port] the step runs in the
// Super_Laser update (the TSW service is not this system's) and the new yaw goes through the host's snap (as snap_face) plus
// the combat facing.
void turn(ClassHost& h, const AbilityObject& o, float rate, ObjectId target) {
    combat::CombatSystem& cs = h.combat();
    if (!o.combat_unit || !cs.has_unit(o.id) || !h.alive_unit(target)) return;
    const Vec3 a = cs.position(o.id), b = cs.position(target), f = cs.facing(o.id);
    const float own = yaw_deg_of(f.x, f.y);
    if (rate <= 0.0f) {
        const combat::CombatConfig& cc = cs.config();
        rate = cs.data().units[cs.desc_index(o.id)].turn_rate *
               (cc.mode == GameMode::Space ? cc.turn_multiplier_space : cc.turn_multiplier_land);
    }
    const float step = std::clamp(wrap_deg(yaw_deg_of(b.x - a.x, b.y - a.y) - own), -rate, rate);
    if (!(step != 0.0f)) return;
    const float yaw = own + step;
    if (h.host().snap_yaw) h.host().snap_yaw(o.id, yaw);
    float sn = 0.0f, c = 1.0f;
    dmath::sincos(yaw * (dmath::kPiF / 180.0f), sn, c);
    cs.set_facing(o.id, Vec3{c, sn, 0.0f});
}

// update 0x715450: the yaw to the target (XY) against the owner's yaw (obj +0x8c), |wrapped difference| <= Firing_Cone.
bool in_cone(const ClassHost& h, const AbilityObject& o, float firing_cone, ObjectId target) {
    if (!h.alive_unit(target)) return false;
    const Vec3 a = h.position(o), b = h.combat().position(target), f = facing_of(h, o);
    const float cone = firing_cone >= 90.0f ? 0.01f : firing_cone;
    return std::abs(wrap_deg(yaw_deg_of(b.x - a.x, b.y - a.y) - yaw_deg_of(f.x, f.y))) <= cone;
}

uint32_t clip_variant(const SuperLaserFields& f) { return static_cast<uint32_t>(std::max(0, f.anim_variant)); }

// §4.14: type 5, index Attack_Anim_Sub_Index, one-shot (parks at its end)
void start_clip(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    sp.phase = 1;
    sp.counter = 0;
    sp.cooldown = static_cast<int32_t>(frame);
    h.play_anim(o, kAnimAttack, {}, clip_variant(class_fields<SuperLaserFields>(s)), false, 1.0f, kAnimStay, frame, 0.0f, true);
}

// 0x714fa0
bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<SuperLaserFields>(s);
    if (!h.alive_unit(target) || !h.range_ok(o, s, target) || !h.has(o, kSuperLaser)) return false;
    sp.applied = 1;
    sp.target = target;
    sp.next = frame + static_cast<uint32_t>(std::max(0, frames_of(f.fire_delay_secs, h.config().fps)));
    sp.frames = -1;
    o.active[kSuperLaser] = 1;
    h.sync_combat(o);
    if (h.desc(o).tactical_super_weapon && f.face_target) {
        sp.phase = 0;  // the TSW pack gets the target and Turn_Rate, facing on; the clip waits for the cone
        sp.counter = 1;
    } else {
        start_clip(c);
    }
    h.event(AbilityEventKind::EffectOn, kSuperLaser, o.id, target, frame);
    return true;
}

// 0x715450
void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<SuperLaserFields>(s);
    const uint32_t fps = h.config().fps;
    const auto ended = [&] { return !counting_down(o, kSuperLaser) && h.desc(o).countdown && o.cd.maximum[kSuperLaser] > 0; };
    // Fire_Continuation (vf13 0x7151c0, the target link dropped [M: the target is gone]): SAP +0x308 := NOW +
    // int(FPS x Fire_Continuation). [port] taken when the update finds the target dead.
    if (sp.frames < 0 && !h.alive_unit(sp.target)) {
        // the add wraps like the machine's (no signed overflow for a huge Fire_Continuation)
        sp.frames = static_cast<int32_t>(frame + static_cast<uint32_t>(std::max(0, frames_of(f.continuation_secs, fps))));
        sp.counter = 0;  // the TSW target no longer resolves: no more turning
    }
    if (sp.frames >= 0) {
        // No-target branch: not fired yet or 55 no longer active -> finish; fired and +0x308 <= NOW -> finish
        // (+0x308 := -1); else the beam is drawn to the remembered point (presentation) - no damage.
        if (sp.phase < 2 || ended() || frame >= static_cast<uint32_t>(sp.frames)) {
            sp.frames = -1;
            h.remove_special(o, sp, frame);
        }
        return;
    }
    if (!h.range_ok(o, s, sp.target)) {  // [port] the target left range (TACTICAL_GAPS §2.3.9)
        h.remove_special(o, sp, frame);
        return;
    }
    if (sp.phase == 0) {
        // Face_Target with TACTICAL_SUPER_WEAPON: turn (while facing is on), then after Fire_Delay the cone gate.
        if (sp.counter) turn(h, o, f.turn_rate, sp.target);
        if (frame < sp.next || !in_cone(h, o, f.firing_cone, sp.target)) return;
        start_clip(c);
    }
    if (sp.phase == 1 && frame >= sp.next &&
        static_cast<float>(frame - static_cast<uint32_t>(sp.cooldown)) * h.clip_timing(o.id, kAnimAttack, {}, clip_variant(f)).rate >=
            static_cast<float>(f.fire_frame)) {  // after Fire_Delay, Fire_Frame on the sub-index clip (§4.13 / §4.14)
        sp.phase = 2;
        h.start_active(o, kSuperLaser);  // 55's active countdown
    }
    if (sp.phase == 2) {
        if (ended()) {
            h.remove_special(o, sp, frame);
            return;
        }
        combat::DamageRequest r;  // every frame while it runs
        r.victim = sp.target;
        r.amount = f.damage_per_frame;
        r.kind = combat::kKindNormal;
        r.source = o.id;
        h.combat().take_damage(r, frame);
    }
}

void remove(ClassCall& c) {
    c.o.active[kSuperLaser] = 0;
    c.h.start_recharge(c.o, kSuperLaser);  // recharge at the end (0x42fb70, §1.11)
    c.h.sync_combat(c.o);
    clear_effect(c.sp);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    const SuperLaserFields d;
    s.fields = SuperLaserFields{.damage_per_frame = p.number("Damage_Per_Frame"),
                                .anim_variant = p.anim_variant(),
                                .fire_frame = p.e.int_or("Fire_Frame", 0),
                                .fire_delay_secs = p.number("Fire_Delay"),
                                .face_target = p.flag("Face_Target"),
                                .turn_rate = p.number("Turn_Rate", d.turn_rate),
                                .firing_cone = p.number("Firing_Cone", d.firing_cone),
                                .continuation_secs = p.number("Fire_Continuation")};
}

}  // namespace

const ClassRules kSuperLaserRules{.accepts = accepts_paired_enemy, .apply = apply, .update = update, .remove = remove, .parse = parse};

}  // namespace alamo::tactical::abilities
