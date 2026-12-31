// Grenade_Attack_Ability (TACTICAL_GAPS §2.3.5): the user stops, faces the target and lobs one Grenade_Type at it.
#include "grenade_attack.hpp"

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"
#include "creations.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    combat::CombatSystem& cs = h.combat();
    if (!h.alive_unit(target)) return false;
    if (class_fields<GrenadeAttackFields>(s).requires_direct_command && !h.direct_order() && cs.ai_player(o.owner)) return false;
    if (!h.range_ok(o, s, target) || s.projectile < 0) return false;
    // S8 t04 (LOB_SOLVER §3.4): Grenade_Type is a category-3 projectile with a lob solution from the unit's
    // position to the target's position (no z adjust); otherwise refused (the ability is not consumed).
    if (!cs.lob_solution(static_cast<uint32_t>(s.projectile), h.position(o), cs.position(target))) return false;
    // S8 t10 follow-up (LOB_SOLVER §3.5 "Facing at apply", last item): with ABILITY_COUNTDOWN and unit ability 22's
    // counter > 0 the apply returns 1 WITHOUT the face / stop / lock / pending block: the request is consumed (a
    // pending order is not retried) and nothing is thrown [M on the meaning; the port applies the flow as read].
    if (h.desc(o).countdown && o.cd.counter[kStickyBomb] > 0) return true;
    toss_start(c, target, kLockGrenade);
    return true;
}

bool toss(const ClassCall& c, const GrenadeAttackFields& f) {
    if (!c.h.alive_unit(c.sp.target) || c.s.projectile < 0) return false;
    // S8 t04 (TACTICAL_GAPS §2.3.5, LOB_SOLVER §5): thrown from the unit through the spawner (the grenade branch: solve, arc,
    // nothing without an arc) with its BOMB armed with the timer. #728: from Grenade_Spawn_Bone (0x700a70 -> 0x12d2a0).
    combat::ProjectileLaunch l = launch_of(c);
    l.from = toss_point(c, f.toss);
    l.target = c.sp.target;
    l.point = c.h.combat().position(c.sp.target);
    l.fuse_seconds = f.fuse_secs > 0.0f ? f.fuse_secs : -1.0f;  // [port] no timer: impact only
    l.toss = true;
    return c.h.combat().launch_projectile(l, c.frame);
}

void update(ClassCall& c) {  // toss once not moving, throw at Spawn_Frame (one projectile)
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<GrenadeAttackFields>(s);
    if (sp.phase == 0) {
        if (h.moving(o)) return;
        sp.phase = 1;
        sp.next = frame;  // toss animation start (-1 = at once)
    }
    const ClipTiming ct = h.clip_timing(o.id, -1, f.toss.anim);
    const float anim = static_cast<float>(frame - sp.next) * ct.rate;
    if (sp.phase == 1 && anim >= f.toss.spawn_frame) {
        sp.phase = 2;  // thrown
        // S8 t06 (LOB_SOLVER §5.2): the throw 0x700a70 returns 0 on a null spawn - the ability is not set active
        // and no recharge starts; the animation still ends the ability as usual.
        if (toss(c, f)) {
            o.active[kStickyBomb] = 1;
            h.start_recharge(o, kStickyBomb);
        }
    }
    // animation end (no Toss_Anim clip: at the throw): targeting / locomotion resume, unlock
    if (sp.phase == 2 && (ct.count <= 0.0f || anim >= ct.end)) h.remove_special(o, sp, frame);
}

void remove(ClassCall& c) { toss_end(c, kLockGrenade); }

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.projectile = p.launched_projectile();
    s.fields = GrenadeAttackFields{toss_fields(p), p.fuse_time(), p.flag("Requires_Direct_Player_Command")};
}

}  // namespace

const ClassRules kGrenadeAttackRules{.accepts = accepts_paired_enemy, .apply = apply, .update = update, .remove = remove,
                                     .parse = parse};

}  // namespace alamo::tactical::abilities
