#include <algorithm>
#include <array>

#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "class_rules.hpp"

namespace alamo::tactical::abilities {

using combat::CombatSystem;

void AbilitySystem::unit_added(Obj& n, uint32_t frame) {
    if (!n.combat_unit) return;
    for (Obj& src : objs_) {
        if (src.dead || src.id == n.id) continue;
        for (SpecialState& sp : src.specials) {
            const SpecialAbilityDesc& s = desc(sp);
            const ClassRules* rules = class_rules(s.cls);
            if (!sp.applied || !rules || !rules->unit_added) continue;
            ClassCall c{*this, src, sp, s, frame};
            rules->unit_added(c, n);
        }
    }
}

// ================================================================================================
// unit-ability handler bodies (§2.1)
// ================================================================================================

bool AbilitySystem::team_gates(Obj& o, uint32_t t, uint32_t frame) {
    // "Gates: Force block, garrison count, no other mode active, all team members pass Can_Activate, locomotor not
    // busy" - the Can_Activate gates (no recharge test) [port: "no other mode active" not modelled].
    return can(o, t, false, true, frame);
}

void AbilitySystem::stop_hold(ObjectId id, uint32_t frame) {
    if (!host_.stop_hold_now || !host_.stop_hold_now(id, frame)) stop_order(id, frame, kStopHold);
}

void AbilitySystem::h_deploy(Obj& o, bool on, uint32_t frame) {
    // 0x3a1ce0 [H flow, M names]: the unit stops; on -> deploy (DeployedBehavior, host), off -> undeploy. No countdown.
    const bool ok = team_gates(o, kDeploy, frame);
    if (on && !ok) return;
    // skai t19 (SKAI_T19_MDU_DEPLOY_BLOCK §1 [H]): 0x3a1ce0 first leaves every coordinator (0x426d50 -> vf4 0x4f7d30: the
    // unit's formation membership and its land attack block stay with the old formation), then adopts (0x39bcb0, one
    // ctor draw; return 0x3a1f81, MOVEMENT §4.7.2), both directions, before Walk Deploy. That is the stop-and-hold; the
    // earlier stop + adopt (kStopAdopt) left a formation member in its formation, whose re-plan then undeployed
    // a Mobile Defense Unit before its Build. With a host, the leave and adopt run here, in this call, before
    // Walk Deploy as in 0x3a1ce0; queued, a stale land attack block re-planned the unit in the services between the
    // activation (a Lua Activate_Ability between ticks) and the event pass, which undeployed it in the deploy's first frame.
    stop_hold(o.id, frame);
    // TRU1 t03 (MOVEMENT §3.2 "Deploy(true)", legacy docs/re/TRU1_GRAVITY_FIELD.md): the Walk locomotor refuses to start a deploy
    // while the unit is in a gravity control field (obj +0x3a1 bit 0x40); the stop above still happened. With a movement
    // host the locomotor refuses it too (MovementSystem deploy_block, every route); this copy covers the host-less path.
    if (on && o.in_gravity_field) return;
    if (host_.deploy) {
        // S8 t11 (MOVEMENT §3.2, AI_TACTICAL §7.3.3 item 3): 0x391260 calls the Walk locomotor's Deploy(on). The locomotor
        // owns the state (0x18 Deploying, clip, 0x19 Deployed; 0x1A Undeploying, clip, 0); the host reports each change
        // with set_deploy_state (Is_Active, kUnitDeploying, kUnitDeployTransition) and raises signal 0x29 at the clip ends.
        if (!host_.deploy(o.id, on, frame)) return;
    } else {
        // [port] no locomotor host: the deploy is instant.
        if (o.deployed == (on ? 1 : 0)) return;
        o.deployed = on ? 1 : 0;
        // the death-clone deploy remap reads "deploying or deployed" (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.2) [port: the
        // DEPLOY state stands in for the walk locomotor's Deployed state 0x19 or its walking-deployed flag, pack +0x2b3].
        combat_->set_flag(o.id, combat::kUnitDeploying, on);
    }
    AbilityEvent e;
    e.kind = AbilityEventKind::Deployed;
    e.type = kDeploy;
    e.id = o.id;
    e.value = on ? 1 : 0;
    e.frame = frame;
    events_.push_back(e);
}

void AbilitySystem::set_deploy_state(ObjectId id, uint8_t walk_state) {
    Obj* o = obj(id);
    if (!o) return;
    const bool deployed = walk_state == 0x19;
    o->deployed = deployed ? 1 : 0;
    if (!combat_->has_unit(id)) return;
    combat_->set_flag(id, combat::kUnitDeploying, deployed);
    combat_->set_flag(id, combat::kUnitDeployTransition, walk_state == 0x18 || walk_state == 0x1A);
    // s78n t11 (TACTICAL_COMBAT §5.4.6 item 4.3): 0x18 alone, for the _Deployed range extents (not while undeploying).
    combat_->set_flag(id, combat::kUnitDeployingIn, walk_state == 0x18);
}

void AbilitySystem::h_jet_pack(Obj& o, ObjectId target, uint32_t frame) {
    // 0x3a38d0 (REMAINING_GAPS §5.3 [H flow]): gates (Force / garrison / mode / team Can_Activate); 2-D distance to the
    // point <= the record's Effective_Radius (+0x20) unless it is negative; an ordinary MOVE of the unit or its whole
    // team to the point, executed through 0x2a7b80 (MoveOrder events with type 17: the JETPACK locomotor, MOVEMENT /
    // REMAINING_GAPS §4.3, does the flight). Countdown on the acting record (the member's in a team, record_of):
    // Expiration_Seconds (+0x28) = 0 -> recharge at once (0x42fb70), else the active phase (0x42fde0). Every shipped
    // user has no Expiration, so 17 is never "active" (the locomotor must not use Is_Active(17) as a flight flag). No RNG.
    // The locomotor swap (0x3a9910, MOVEMENT §3.1.1; type +0x74) is the host's, on the MoveOrder event
    // (MovementSystem::use_secondary_locomotor). [port] not modelled: the order record's non-default fields (4, 0x3f,
    // 0x1000001, -999 [L meaning]).
    if (!team_gates(o, kJetPack, frame)) return;
    const UnitAbilityRecord* r = record_of(o, kJetPack);
    if (!r || target == kNoObject || !combat_->has_unit(target)) return;
    const Vec3 p = combat_->position(target);
    if (r->effective_radius >= 0.0f && combat::distance_xy(position(o), p) > r->effective_radius) return;
    const Obj* team = o.is_container ? &o : (o.container != kNoObject ? obj(o.container) : nullptr);
    if (team) {
        for (ObjectId m : team->members)
            if (alive_unit(m)) move_order(m, p, frame, kJetPack);
    } else if (o.combat_unit) {
        move_order(o.id, p, frame, kJetPack);
    }
    if (r->expiration_seconds == 0.0f) {
        start_recharge(o, kJetPack);
    } else {
        start_active(o, kJetPack);
    }
}

void AbilitySystem::h_eject_thief(Obj& o, uint32_t frame) {
    // REMAINING_GAPS §5.1 [H flow, M meaning]: the off path of EJECT_VEHICLE_THIEF (46), shared by CAPTURE_VEHICLE (18) off
    // (inline in 0x38a350; runs before set_active writes the slot byte, so "active" is the state being left).
    // 1. 18 present and active (0x39b950(obj, 18, 1)): its recharge restarts.
    if (has(o, kCaptureVehicle) && active_state(o, kCaptureVehicle)) start_recharge(o, kCaptureVehicle);
    // 2. 46 present and active (team members included): the thief = the FIRST occupant of the vehicle's container list;
    //    none -> nothing happens.
    if (!has(o, kEjectVehicleThief) || !active_state(o, kEjectVehicleThief)) return;
    const ObjectId thief = host_.first_occupant ? host_.first_occupant(o.id) : kNoObject;
    if (thief == kNoObject) return;
    // 3. unless the vehicle is already dying (+0x3a0 bit 0x40): Take_Damage(kind 0xD, 1,000,000, source = thief)
    //    (0x3a9e30) - the eject KILLS the stolen vehicle, credited to the thief. The thief leaves through the vehicle's
    //    death / garrison release (host); the death path makes its usual draws, the eject itself none.
    const ObjectId vid = o.id;
    if (o.combat_unit && alive_unit(vid)) {
        combat::DamageRequest r;
        r.victim = vid;
        r.kind = combat::kKindVehicleThief;  // 0xD
        r.amount = 1000000.0f;
        r.source = thief;
        combat_->take_damage(r, frame);
    }
    // 4. the thief's 18 starts recharging (0x3a9840).
    if (Obj* t = obj(thief)) start_recharge(*t, kCaptureVehicle);
}

void AbilitySystem::h_barrage(Obj& o, bool on, ObjectId target, uint32_t frame) {
    // 0x3a1930 / BarrageAreaBehavior (§2.2) [H].
    if (on) {
        if (o.barrage) return;  // re-target exception: true while running
        if (target == kNoObject || !combat_->has_unit(target)) return;
        Vec3 p = combat_->position(target);
        if (host_.point_fogged && host_.point_fogged(o.owner, p, true)) return;  // refused when fogged (force 1)
        const UnitAbilityRecord* r = record_of(o, kBarrage);
        const auto z = static_cast<float>(r ? r->target_position_z_offset : 0);
        p = Vec3{p.x + z, p.y + z, p.z + z};  // Target_Position_Z_Offset on x, y AND z (quirk)
        int32_t enemy_player = -1;  // the shooter's first enemy player (0x294910)
        for (int32_t q = 0; q < static_cast<int32_t>(combat_->player_count()) && enemy_player < 0; ++q)
            if (enemy(o.owner, q)) enemy_player = q;
        SpawnRequest sr;
        sr.purpose = SpawnPurpose::BarrageTarget;
        sr.position = p;
        sr.owner = enemy_player;
        sr.source = o.id;
        sr.ability_type = kBarrage;
        request_spawn(sr);  // the host builds and executes the Attack command on it (one id)
        o.barrage = 1;
        return;
    }
    if (active_state(o, kBarrage) && !o.cd.recharging(kBarrage)) deactivate_early(o, kBarrage, frame);
    o.barrage = 0;  // stop (0x592420)
}

void AbilitySystem::h_spread_out(Obj& o, bool on, uint32_t frame) {
    // 0x3a3500: on -> start active, off -> early deactivate; every member +0x448 := on (default idle Idle Crouch,
    // §6.2); the formation re-layout is the host's [M spacing].
    if (!team_gates(o, kSpreadOut, frame) && on) return;
    if (on) {
        start_active(o, kSpreadOut);
    } else {
        deactivate_early(o, kSpreadOut, frame);
    }
    o.spread = on ? 1 : 0;
    for (ObjectId m : o.members)
        if (Obj* mo = obj(m)) mo->spread = on ? 1 : 0;
}

void AbilitySystem::h_replenish(Obj& o, uint32_t frame) {
    // 0x3a2970: missing squadron members (vs the type's list +0x978/+0x980) are re-created at the formation slots
    // (one id each) - the host knows the composition and creates them for the Wingman request [port]; recharge 44.
    (void)frame;
    Obj* team = o.is_container ? &o : (o.container != kNoObject ? obj(o.container) : nullptr);
    SpawnRequest r;
    r.purpose = SpawnPurpose::Wingman;
    r.owner = o.owner;
    r.source = o.id;
    r.target = team ? team->id : o.id;
    r.position = position(team ? *team : o);
    r.ability_type = kReplenishWingmen;
    request_spawn(r);
    start_recharge(o, kReplenishWingmen);
}

void AbilitySystem::h_instant(Obj& o, uint32_t t, ObjectId target, uint32_t frame) {
    // 0x3a3e20 (19, 23-26, 28, 35, 36, 42; SELF_DESTRUCT 39): Can_Activate(t, 1) (skipped for 39), Has_Ability; creates
    // Spawned_Object_Type at the point (the unit position without one), unit facing, owner (one id). A projectile gets
    // source := user and the target id; a BOMB is armed with Bomb_Countdown_Seconds. Recharge (not for 39). The
    // gameplay effect is the spawned object's detonation (§1.10).
    if (t != kSelfDestruct && !can(o, t, true, true, frame)) return;
    const UnitAbilityRecord* r = record_of(o, t);
    if (!r) return;
    const bool real_target = target != kNoObject && target != o.id && combat_->has_unit(target) &&
                             !(combat_->flags(target) & combat::kUnitSkipTargeting);
    const Vec3 at = (target != kNoObject && combat_->has_unit(target)) ? combat_->position(target) : position(o);
    if (t == kFowRevealPing || r->spawned_projectile < 0) {
        // fog follow-up path: the host spawns the record's type (FOW ping projectiles reveal through REVEAL) [M].
        if (!r->spawned_object_type.empty())
            event(AbilityEventKind::SpawnObject, static_cast<uint8_t>(t), o.id, target != kNoObject ? target : o.id, frame);
    } else {
        combat::ProjectileLaunch l;
        l.shooter = o.combat_unit ? o.id : kNoObject;
        if (!o.combat_unit)
            for (ObjectId m : o.members)
                if (alive_unit(m)) {
                    l.shooter = m;
                    break;
                }
        l.owner = o.owner;
        l.projectile = static_cast<uint32_t>(r->spawned_projectile);
        l.from = at;
        l.point = at;
        l.target = real_target ? target : kNoObject;
        l.fuse_seconds = r->bomb_countdown_seconds > 0.0f ? r->bomb_countdown_seconds : 0.0f;  // [port] detonates here
        if (l.target != kNoObject) l.fuse_seconds = -1.0f;  // a projectile with a target flies to it
        combat_->launch_projectile(l, frame);
        event(AbilityEventKind::EffectOn, static_cast<uint8_t>(t), o.id, target, frame);
    }
    if (t != kSelfDestruct) start_recharge(o, t);
}

void AbilitySystem::deploy_troopers(Obj& o, const UnitAbilityRecord& r, uint32_t frame) {
    // REMAINING_GAPS §5.2 [H] (state 4 of 0x591a90 -> 0x590730). No draws. The spawn does not read
    // Max_Num_Spawned_Objects (Can_Activate does); the troopers of one spawn form one squad [port: the state-7 grouping by
    // owner player always gives one group here], numbered per unit.
    (void)frame;
    const int32_t squad = o.squads_formed;
    // Spawned type: its Company_Units, else Squadron_Units; neither (or no model) -> state 10 (failed, nothing spawned).
    member_scratch_.clear();
    if (r.spawned_type < 0) return;
    if (host_.company_members) {
        if (!host_.company_members(r.spawned_type, member_scratch_) || member_scratch_.empty()) return;
    } else {
        member_scratch_.push_back(r.spawned_type);  // [port] host without the query: the type is its own single member
    }
    // N = member count - troopers already deployed (behaviour data +0x40).
    const int32_t n = static_cast<int32_t>(member_scratch_.size()) - o.troopers_deployed;
    const Vec3 facing = o.combat_unit ? combat_->facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
    int32_t spawned = 0;
    // Owner_Attachment_Bone list by index i: a bone the render model lacks is skipped but still uses member index i; each
    // found bone spawns member type i (one id each) at the bone, owner's facing and player. Stops at N.
    for (size_t i = 0; i < r.owner_attachment_bones.size() && spawned < n; ++i) {
        if (i >= member_scratch_.size()) break;  // [M] more bones than members
        Vec3 p = position(o);
        if (host_.bone_position) {
            const int found = host_.bone_position(o.id, r.owner_attachment_bones[i], p);
            if (found < 0) return;  // no model: state 10
            if (found == 0) continue;
        }
        SpawnRequest sr;
        sr.purpose = SpawnPurpose::Troopers;
        sr.object_type = member_scratch_[i];
        sr.position = p;
        sr.facing = facing;
        sr.owner = o.owner;
        sr.source = o.id;
        sr.ability_type = kDeployTroopers;
        sr.bone = static_cast<int32_t>(i);
        sr.squad = squad;
        request_spawn(sr);
        o.troopers_deployed += 1;  // +0x40 += 1 (the id joins the trooper list +0x10 in bind_spawn)
        ++spawned;
    }
    if (spawned > 0) o.squads_formed += 1;
}

int32_t AbilitySystem::live_squads(const Obj& o) const {
    // cu8f t06 (CU8F_T04_T06_RE §3.2): deploy pack +0x58 = the squads list count. A squad's entry goes when the squad is
    // removed from the game (signal 0x28 [M]): [port] a squad is live while one of its bound troopers is still a combat
    // unit, or while one of its spawn requests is not bound yet. Squad numbers ascend in spawn order, so equal numbers
    // are adjacent.
    int32_t n = 0, last = -1, bound_max = -1;
    for (size_t i = 0; i < o.troopers.size() && i < o.trooper_squads.size(); ++i) {
        const int32_t q = o.trooper_squads[i];
        bound_max = std::max(bound_max, q);
        if (q == last || !combat_->has_unit(o.troopers[i])) continue;
        ++n;
        last = q;
    }
    for (const SpawnRequest& r : spawns_)
        if (r.purpose == SpawnPurpose::Troopers && r.source == o.id && r.squad > bound_max && r.squad != last) {
            ++n;
            last = r.squad;
        }
    return n;
}

int32_t AbilitySystem::trooper_squads(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? live_squads(*o) : 0;
}

}  // namespace alamo::tactical::abilities
