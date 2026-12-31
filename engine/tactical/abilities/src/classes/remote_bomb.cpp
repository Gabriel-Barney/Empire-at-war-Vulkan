// Remote_Bomb_Ability (LOB_SOLVER §3.5): the user tosses one Bomb_Type, which DETONATE_REMOTE_BOMB (65) sets off (0x280ec0).
#include "remote_bomb.hpp"

#include <algorithm>
#include <vector>

#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"
#include "creations.hpp"

namespace alamo::tactical::abilities {
namespace {

// 0x39b1a0 / obj +0x2b0: a garrisoned target is range-tested through its host.
ObjectId range_target(const ClassHost& h, ObjectId target) {
    if (!(h.combat().flags(target) & combat::kUnitGarrisoned)) return target;
    const ObjectId holder = h.world().garrison_holder(target);
    return holder != kNoObject ? holder : target;
}

bool apply(ClassCall& c, ObjectId target, int32_t) {  // 0x719c90
    auto& [h, o, sp, s, frame] = c;
    combat::CombatSystem& cs = h.combat();
    if (s.projectile < 0) return false;
    if (sp.applied) return false;  // [port] a toss is running (retail would overwrite the pending pack)
    // Range tests 0x48d820 / 0x48e100 against the target's garrison host when it is garrisoned; the solve uses the target
    // itself: Bomb_Type needs a lob solution from the unit's position to the target's position + Ranged_Target_Z_Adjust
    // (0x398440).
    const bool has_target = target != kNoObject && cs.has_unit(target);
    if (has_target && (!h.range_ok(o, s, range_target(h, target)) ||
                       !cs.lob_solution(static_cast<uint32_t>(s.projectile), h.position(o), cs.target_point(target))))
        return false;
    // No toss and no recharge yet. [port] Without a target object the bomb is placed at the unit at the toss.
    toss_start(c, has_target ? target : kNoObject, kLockRemoteBomb);
    h.event(AbilityEventKind::EffectOn, kPlaceRemoteBomb, o.id, target, frame);  // the presentation (0x48e4d0)
    return true;
}

// Spawn_Projectile launch point L (§5.1, ABILITIES_HARDPOINTS §2.9 "Garrisoned thrower"). A garrisoned
// thrower whose host lists gun bones: the candidates are the bones (host's current ALT, current pose, table order)
// whose x-axis yaw lies within 60 degrees of the yaw from the host position to the target's raw position
// (combat::garrison_bone_within, as combat's garrison_muzzle); n >= 2 -> one synced Get_Int(0, n - 1), n = 1 -> no
// draw; the chosen bone's translation is L. None within -> the normal muzzle.
Vec3 launch_point(const ClassCall& c, const TossFields& t, ObjectId target) {
    const combat::CombatSystem& cs = c.h.combat();
    if (c.o.combat_unit && cs.has_unit(c.o.id) && (cs.flags(c.o.id) & combat::kUnitGarrisoned) && c.h.host().garrison_fire_bones &&
        cs.has_unit(target)) {
        const ObjectId holder = c.h.world().garrison_holder(c.o.id);
        Vec3 at;
        std::vector<combat::GarrisonFireBone> bones;
        if (holder != kNoObject && c.h.host().garrison_fire_bones(holder, at, bones)) {
            const Vec3 aim = cs.position(target);
            std::erase_if(bones, [&](const combat::GarrisonFireBone& b) { return !combat::garrison_bone_within(b.yaw_deg, at, aim); });
            if (!bones.empty()) {
                const auto n = static_cast<int32_t>(bones.size());
                return bones[static_cast<size_t>(n >= 2 ? c.h.draw_int(0, n - 1) : 0)].pos;
            }
        }
    }
    return toss_point(c, t);
}

// 0x71a200: Bomb_Type through the spawner (shooter = the unit, target = the target object, Spawn_Bone). Only when a
// bomb spawned does the PLACE_REMOTE_BOMB recharge start (§5.2: a null spawn starts none and is not retried). The bomb
// gets no BOMB timer (§6.4): only DETONATE_REMOTE_BOMB sets it off. [M] A target that died before the toss: no spawn.
void toss(ClassCall& c, const TossFields& t) {
    auto& [h, o, sp, s, frame] = c;
    combat::CombatSystem& cs = h.combat();
    if (s.projectile < 0) return;
    combat::ProjectileLaunch l = launch_of(c);
    if (sp.target != kNoObject) {
        if (!h.alive_unit(sp.target)) return;
        l.from = launch_point(c, t, sp.target);
        l.target = sp.target;
        l.point = cs.position(sp.target);
        l.toss = true;  // fuse_seconds stays < 0: never armed
    } else {  // [port] no target object (no command-57 point here): placed at the unit, armed until detonated
        l.from = h.position(o);
        l.point = l.from;
        l.fuse_seconds = 1.0e9f;
    }
    if (cs.launch_projectile(l, frame) && cs.projectile_count() > 0) {
        h.remote_bombs().push_back(RemoteBomb{o.owner, cs.projectile(cs.projectile_count() - 1).serial});
        h.start_recharge(o, kPlaceRemoteBomb);
    }
    // S8 t10 (LOB_SOLVER §3.5 "MARKER removal"): after the spawn attempt, whether or not a bomb spawned, a MARKER target
    // is killed (0x391310(marker, 1)); the host knows which objects are markers (its Dummy_Barrage_Targets).
    if (sp.target != kNoObject) h.event(AbilityEventKind::MarkerTossed, kPlaceRemoteBomb, o.id, sp.target, frame);
}

void update(ClassCall& c) {  // 0x719ee0; phase 0 waiting to stop, 1 Toss_Anim, 2 tossed
    auto& [h, o, sp, s, frame] = c;
    const TossFields& t = class_fields<RemoteBombFields>(s).toss;
    if (sp.phase == 0) {  // 1. wait while the locomotor still moves, then start the toss
        if (h.moving(o)) return;
        sp.phase = 1;
        sp.next = frame;
        if (t.anim.empty()) {  // Toss_Anim -1: toss at once; no animation runs, so the same service ends it
            toss(c, t);
            sp.phase = 2;
            h.remove_special(o, sp, frame);
            return;
        }
        // Toss_Anim one-shot (0x3a92f0, speed 1). sp.counter = the play was recorded (clip data): later plays that
        // replace it are seen as an interruption.
        // [port] 0xFFFF, blend 0; sp.cooldown = the variant played (its clip times the toss and the end)
        sp.cooldown = static_cast<int32_t>(h.play_anim(o, -1, t.anim, kDrawVariant, false, 1.0f, kAnimIdle, frame));
        const int32_t type = h.anim_type_of(t.anim);
        sp.counter = (type >= 0 && o.anim_type == type && o.anim_start == frame) ? 1 : 0;
    }
    // 3. the animation was replaced: the same cleanup, no toss.
    if (sp.counter != 0 && (o.anim_type != h.anim_type_of(t.anim) || o.anim_start != sp.next)) {
        h.remove_special(o, sp, frame);
        return;
    }
    // 2. animation frame >= Spawn_Frame (n x rate, §4.13; [port] no clip: rate 1): toss once (the
    // recharge only when a bomb spawned); at its end (no clip: at the toss) unlock and end the ability.
    const ClipTiming ct = h.clip_timing(o.id, -1, t.anim, static_cast<uint32_t>(std::max(0, sp.cooldown)));
    const float anim = static_cast<float>(frame - sp.next) * ct.rate;
    if (sp.phase == 1 && anim >= t.spawn_frame) {
        sp.phase = 2;
        toss(c, t);
    }
    if (ct.count > 0.0f ? anim >= ct.end : sp.phase == 2) h.remove_special(o, sp, frame);
}

void remove(ClassCall& c) { toss_end(c, kLockRemoteBomb); }

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.projectile = p.launched_projectile();
    s.fields = RemoteBombFields{toss_fields(p)};
}

}  // namespace

const ClassRules kRemoteBombRules{.accepts = accepts_point, .apply = apply, .update = update, .remove = remove, .parse = parse};

}  // namespace alamo::tactical::abilities
