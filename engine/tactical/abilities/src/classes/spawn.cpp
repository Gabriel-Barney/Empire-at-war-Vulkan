// Spawn_Ability (MCX4_RE_ANSWERS_TACTICAL §14): the user sends a bomber at the target, which detonates where it stops. State in the
// SpecialState [port]: phase 0 idle / 1 creation countdown (`next` = the creation frame) / 2 bomber requested / 3 bomber bound /
// 4 bomber ordered (`next` = that frame); `cooldown` = the frame the recharge ends; `frames` = the last release frame (+0x3b4);
// `victims` = {the tracked bomber}.
#include "spawn.hpp"

#include <algorithm>

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "class_tools.hpp"
#include "creations.hpp"

namespace alamo::tactical::abilities {
namespace {

ObjectId bomber_of(const SpecialState& sp) { return sp.victims.empty() ? kNoObject : sp.victims.front(); }

// 0x71e1d0: a live object hostile to the user's owner. [port] "not a projectile, not dying, has a model" = a live combat unit.
bool accepts(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc&, ObjectId target, uint32_t) {
    return h.alive_unit(target) && h.enemy(user.owner, h.combat().owner(target));
}

bool apply(ClassCall& c, ObjectId target, int32_t) {  // 0x71db50 [H]
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<SpawnFields>(s);
    const uint32_t fps = h.config().fps;
    if (!accepts(h, o, s, target, frame) || !h.range_ok(o, s, target)) return false;
    if (s.spawn_type < 0) return false;  // [port] no Object_Type: nothing could be created
    if (sp.phase != 0 || !sp.victims.empty()) return false;         // a bomber is pending or tracked
    if (static_cast<int64_t>(frame) < sp.cooldown) return false;    // the recharge countdown is > 0
    if (sp.frames > 0 && frame < static_cast<uint32_t>(sp.frames) + fps) return false;  // < 1 s since the last release
    // 1. hold the user ([port] the stop-and-hold), Attack (5) blend 0.1 speed 1, the yaw snapped to the target
    h.stop_order(o.id, frame, kStopHold);
    h.queue_play(o.id, kAnimAttack, kDrawVariant, false, 0.1f, 1.0f, frame);
    h.snap_face(o, target);
    // 2. creation countdown max(1, int(FPS x delay)); recharge int(FPS x Recharge_Time_In_Seconds) from now.
    // [port] the creation runs on frame + countdown (retail counts it down in the per-frame update).
    sp.next = frame + static_cast<uint32_t>(std::max(1, frames_of(f.creation_delay_secs, fps)));
    sp.cooldown = static_cast<int32_t>(frame) + std::max(0, frames_of(f.recharge_secs, fps));
    // 3. [port] the Target_Particle_Effect at the bone is presentation: not created.
    sp.applied = 1;
    sp.phase = 1;
    sp.target = target;
    h.event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
    return true;
}

void request_bomber(ClassCall& c, const SpawnFields& f) {
    Vec3 at = c.h.position(c.o);
    if (Vec3 bp; !f.bone.empty() && c.h.host().bone_position && c.h.host().bone_position(c.o.id, f.bone, bp) >= 0) at = bp;
    SpawnRequest q = creation_of(c, SpawnPurpose::Bomber, at, c.sp.trigger);
    q.target = c.sp.target;
    c.h.request_spawn(q);
}

void update(ClassCall& c) {  // 0x71e290 [H]
    auto& [h, o, sp, s, frame] = c;
    const ObjectId bomber = bomber_of(sp);
    switch (sp.phase) {
        case 1:
            if (frame < sp.next) return;
            if (!h.alive_unit(sp.target)) break;  // the target is gone: nothing is spawned
            request_bomber(c, class_fields<SpawnFields>(s));
            sp.phase = 2;
            return;
        case 2: break;  // [port] the host binds the bomber in the frame of the request: none came, so no bomber
        case 3:
            if (!h.alive_unit(bomber)) break;  // [L] killed before it stopped: no explosion
            // Issue_Auto_Target at the target and a coordinator Move_To it. [port] issued one update after the creation
            // (the bomber exists only after this tick's host pass); a gone target leaves the bomber standing, so it
            // detonates at the next stop test.
            if (h.alive_unit(sp.target)) {
                h.combat().order_attack(bomber, sp.target);
                h.move_order(bomber, h.combat().position(sp.target), frame, sp.trigger);
            }
            sp.phase = 4;
            sp.next = frame;
            return;
        default: {
            if (!h.alive_unit(bomber)) break;
            // the bomber detonates once it has stopped moving. [port] not before 2 frames after the orders (the
            // move starts with the host's movement pass).
            const bool moving = h.host().moving ? h.host().moving(bomber) : h.combat().moved(bomber);
            if (frame <= sp.next + 1 || moving) return;
        }
    }
    h.remove_special(o, sp, frame);
}

// The detonation 0x71dff0 [H]: a tracked, existing bomber -> Explosion_Type for the user's owner at the bomber's aim point
// (position + Ranged_Target_Z_Adjust), shot by the bomber; then the bomber takes 9999 damage of kind 9 and dies the normal
// way. Bomber := none, release stamp := now.
void remove(ClassCall& c) {
    combat::CombatSystem& cs = c.h.combat();
    if (const ObjectId bomber = bomber_of(c.sp); c.h.alive_unit(bomber)) {
        if (c.s.projectile >= 0) {
            combat::ProjectileLaunch l = launch_of(c);
            l.shooter = bomber;
            l.from = cs.target_point(bomber);
            l.point = l.from;
            l.fuse_seconds = 0.0f;  // [port] the explosion object detonates where it is created
            (void)cs.launch_projectile(l, c.frame);
        }
        combat::DamageRequest r;
        r.victim = bomber;
        r.amount = 9999.0f;
        r.kind = 9;
        r.source = bomber;
        (void)cs.take_damage(r, c.frame);
    }
    c.sp.victims.clear();
    c.sp.frames = static_cast<int32_t>(c.frame);
    c.sp.phase = 0;
}

// The bomber of a user still waiting for it becomes the tracked bomber (+0x39c); the orders follow at the user's next update.
bool bound(SpecialState& sp, ObjectId id) {
    if (sp.phase != 2) return false;
    sp.victims.assign(1, id);
    sp.phase = 3;
    return true;
}

// The object-removed notice 0x71de50: the removed object is a tracked bomber -> none (no explosion, no release stamp); it is
// the registered target -> the target is dropped. [port] the stop of a removed target is not issued (it is gone).
void object_removed(SpecialState& sp, ObjectId id) {
    if (bomber_of(sp) == id) sp.victims.clear();
    if (sp.target == id) sp.target = kNoObject;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.spawn_type = p.created_type();
    s.projectile = p.launched_projectile();
    s.fields = SpawnFields{p.creation_delay(), std::max(0.0f, p.number("Recharge_Time_In_Seconds", 1.0f)), p.spawn_bone()};
}

}  // namespace

const ClassRules kSpawnRules{.accepts = accepts, .apply = apply, .update = update, .remove = remove, .parse = parse,
                             .bound = bound, .object_removed = object_removed};

}  // namespace alamo::tactical::abilities
