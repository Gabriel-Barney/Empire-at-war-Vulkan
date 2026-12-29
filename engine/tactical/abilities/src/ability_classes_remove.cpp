#include "ability_classes_internal.hpp"

namespace alamo::tactical::abilities {

using combat::DamageRequest;
using combat::HardpointKind;
using combat::ModList;
using namespace class_detail;

// ================================================================================================
// remove (vf31)
// ================================================================================================

void AbilitySystem::spawn_detonate(Obj& o, SpecialState& sp, uint32_t frame) {
    // mcx4 t06 (Spawn_Ability detonation 0x71dff0 [H], §14; also the remove): a tracked, existing bomber -> Explosion_Type
    // for the user's owner at the bomber's aim point (position + Ranged_Target_Z_Adjust), shot by the bomber; then the
    // bomber takes 9999 damage of kind 9 and dies the normal way. Bomber := none, release stamp := now.
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    const ObjectId bomber = sp.victims.empty() ? kNoObject : sp.victims.front();
    if (alive_unit(bomber)) {
        if (s.projectile >= 0) {
            combat::ProjectileLaunch l;
            l.shooter = bomber;
            l.owner = o.owner;
            l.projectile = static_cast<uint32_t>(s.projectile);
            l.from = combat_->target_point(bomber);
            l.point = l.from;
            l.fuse_seconds = 0.0f;  // [port] the explosion object detonates where it is created
            (void)combat_->launch_projectile(l, frame);
        }
        combat::DamageRequest r;
        r.victim = bomber;
        r.amount = 9999.0f;
        r.kind = 9;
        r.source = bomber;
        (void)combat_->take_damage(r, frame);
    }
    sp.victims.clear();
    sp.frames = static_cast<int32_t>(frame);
    sp.phase = 0;
}

void AbilitySystem::spawn_object_removed(ObjectId id) {
    // mcx4 t06 (Spawn_Ability object-removed notice 0x71de50, §14): the removed object is a tracked bomber -> none (no
    // explosion, no release stamp); it is the registered target -> the target is dropped. [port] the stop of a removed
    // target is not issued (it is gone).
    for (Obj& u : objs_)
        for (SpecialState& sp : u.specials) {
            if (data_->specials[sp.desc].cls != C::Spawn) continue;
            if (!sp.victims.empty() && sp.victims.front() == id) sp.victims.clear();
            if (sp.target == id) sp.target = kNoObject;
        }
}

void AbilitySystem::class_remove(Obj& o, SpecialState& sp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    if (const ClassRules* rules = class_rules(s.cls)) {
        ClassCall c{*this, o, sp, s, frame};
        if (rules->remove) rules->remove(c);
        else clear_effect(sp);
        return;
    }
    switch (s.cls) {
        case C::Spawn: spawn_detonate(o, sp, frame); return;
        case C::Cable:  // a paralyzed walker is unlocked (0x3a8e50(target, 0)) when no other cable holds it
            if (Obj* t = obj(sp.target); t && sp.phase == kCableParalyzed && t->cable_holds > 0)
                if (--t->cable_holds == 0) lock_pair(*t, kLockCable, false, frame);
            sp.phase = 0;
            sp.counter = 0;
            return;
        case C::CancelSpecial: {  // remove 0x6f40c0 - SAP_Enable_All on each disabled target, then End_Effect
            std::vector<ObjectId> v;
            v.swap(sp.victims);
            for (const ObjectId t : v) set_abilities_disabled(t, false, frame);
            break;
        }
        case C::SuperLaser:
            o.active[kSuperLaser] = 0;
            start_recharge(o, kSuperLaser);  // recharge at the end (0x42fb70, §1.11)
            sync_combat(o);
            break;
        case C::LeechShields:  // remove 0x717f70: 58 off, the list-1 entries of this source deleted, effect destroyed
            o.active[kLeechShields] = 0;
            if (o.combat_unit)
                combat_->remove_unit_modifiers_in_list(o.id, ModList::Damage, o.id, s.name_crc);
            sync_combat(o);
            break;
        case C::MaximumFirepower:
            o.active[kMaximumFirepower] = 0;
            start_recharge(o, kMaximumFirepower);
            sync_combat(o);
            // s78n t05 (HERO_CLASH §8.2): 0x707390 clears the incognito flag (+0x3a1 & 0x10) of the team members. [port]
            // the user itself too (a non-team user stands for its own team).
            if (o.combat_unit && combat_->has_unit(o.id)) combat_->set_flag(o.id, combat::kUnitIncognito, false);
            for (const ObjectId m : members_of(o.id))
                if (combat_->has_unit(m)) combat_->set_flag(m, combat::kUnitIncognito, false);
            break;
        case C::CorruptSystems:
            if (Obj* v = obj(sp.target)) v->corrupted = 0;
            break;
        case C::ForceCloak:
            if (o.stealthed) break_stealth(o, frame);
            break;
        case C::GrenadeAttack:  // vf4 0x700d00: targeting / locomotor re-enabled, unlock (A1_READINGS §28.9)
            lock_pair(o, kLockGrenade, false, frame);
            if (o.combat_unit && combat_->has_unit(o.id)) combat_->set_flag(o.id, combat::kUnitTargetingSuspended, false);  // S8 t25
            break;
        case C::RemoteBomb:  // S8 t06 (0x719ee0 end / interruption): TARGETING and the locomotor enabled, unlock
            lock_pair(o, kLockRemoteBomb, false, frame);
            if (o.combat_unit && combat_->has_unit(o.id)) combat_->set_flag(o.id, combat::kUnitTargetingSuspended, false);  // S8 t25
            break;
        case C::Earthquake:  // §4.14 remove: FB_Release / FTK_Release one-shot, then the idle loop
        case C::Telekinesis:
            play_anim(o, s.cls == C::Earthquake ? kAnimFbRelease : kAnimFtkRelease, {}, kDrawVariant, false, 1.0f, kAnimIdleLoop0, frame,
                      0.2f);
            break;
        default: break;
    }
    clear_effect(sp);
}

// ================================================================================================
// Remote_Bomb toss (legacy docs/re/LOB_SOLVER.md §3.5, §5.1, §5.2)
// ================================================================================================

ObjectId AbilitySystem::remote_bomb_range_target(ObjectId target) const {
    // 0x39b1a0 / obj +0x2b0: a garrisoned target is range-tested through its host.
    if (target == kNoObject || !combat_->has_unit(target) || !(combat_->flags(target) & combat::kUnitGarrisoned)) return target;
    const ObjectId h = world_->garrison_holder(target);
    return h != kNoObject ? h : target;
}

Vec3 AbilitySystem::remote_bomb_launch(Obj& o, const SpecialAbilityDesc& s, ObjectId target) {
    // Spawn_Projectile launch point L (§5.1, ABILITIES_HARDPOINTS §2.9 "Garrisoned thrower"). A garrisoned
    // thrower whose host lists gun bones: the candidates are the bones (host's current ALT, current pose, table order)
    // whose x-axis yaw lies within 60 degrees of the yaw from the host position to the target's raw position
    // (combat::garrison_bone_within, as combat's garrison_muzzle); n >= 2 -> one synced Get_Int(0, n - 1), n = 1 -> no
    // draw; the chosen bone's translation is L. None within -> the normal muzzle.
    if (o.combat_unit && combat_->has_unit(o.id) && (combat_->flags(o.id) & combat::kUnitGarrisoned) &&
        host_.garrison_fire_bones && combat_->has_unit(target)) {
        const ObjectId holder = world_->garrison_holder(o.id);
        Vec3 hp;
        std::vector<combat::GarrisonFireBone> bones;
        if (holder != kNoObject && host_.garrison_fire_bones(holder, hp, bones) && !bones.empty()) {
            const Vec3 tp = combat_->position(target);
            std::vector<Vec3> within;
            for (const combat::GarrisonFireBone& b : bones)
                if (combat::garrison_bone_within(b.yaw_deg, hp, tp)) within.push_back(b.pos);
            if (!within.empty()) {
                const auto n = static_cast<int32_t>(within.size());
                return within[static_cast<size_t>(n >= 2 ? draw_int(0, n - 1) : 0)];
            }
        }
    }
    // The request's bone: Spawn_Bone on the unit's model (0x12d2a0); no such bone -> the shooter's position + its own
    // Ranged_Target_Z_Adjust (0x398440).
    if (!s.spawn_bone.empty() && host_.bone_position) {
        Vec3 p;
        if (host_.bone_position(o.id, s.spawn_bone, p) > 0) return p;
    }
    return o.combat_unit ? combat_->target_point(o.id) : position(o);
}

bool AbilitySystem::remote_bomb_toss(Obj& o, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame) {
    // 0x71a200: Bomb_Type through the spawner (shooter = the unit, target = the target object, Spawn_Bone). Only when a
    // bomb spawned does the PLACE_REMOTE_BOMB recharge start (§5.2: a null spawn starts none and is not retried). The bomb
    // gets no BOMB timer (§6.4): only DETONATE_REMOTE_BOMB sets it off. [M] A target that died before the toss: no spawn.
    if (s.projectile < 0) return false;
    combat::ProjectileLaunch l;
    l.shooter = o.combat_unit ? o.id : kNoObject;
    l.owner = o.owner;
    l.projectile = static_cast<uint32_t>(s.projectile);
    if (target != kNoObject) {
        if (!alive_unit(target)) return false;
        l.from = remote_bomb_launch(o, s, target);
        l.target = target;
        l.point = combat_->position(target);
        l.toss = true;  // fuse_seconds stays < 0: never armed
    } else {  // [port] no target object (no command-57 point here): placed at the unit, armed until detonated
        l.from = position(o);
        l.point = l.from;
        l.fuse_seconds = 1.0e9f;
    }
    const bool spawned = combat_->launch_projectile(l, frame) && combat_->projectile_count() > 0;
    if (spawned) {
        remote_bombs_.push_back(RemoteBomb{o.owner, combat_->projectile(combat_->projectile_count() - 1).serial});
        start_recharge(o, kPlaceRemoteBomb);
    }
    // S8 t10 (LOB_SOLVER §3.5 "MARKER removal"): after the spawn attempt, whether or not a bomb spawned, a MARKER target
    // is killed (0x391310(marker, 1)); the host knows which objects are markers (its Dummy_Barrage_Targets).
    if (target != kNoObject) event(AbilityEventKind::MarkerTossed, kPlaceRemoteBomb, o.id, target, frame);
    return spawned;
}

// ================================================================================================
// victim scans
// ================================================================================================

uint32_t AbilitySystem::wave_victims(Obj& o, SpecialState& sp, float radius, std::vector<ObjectId>& out) {
    // 0x2a9ff0 (mode 2) around the owner: enemy, applicable filter, alive, not 0x80 / 0x02, not garrisoned, not already
    // in the per-cast id list; ascending id.
    out.clear();
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    const Vec3 me = position(o);
    for (size_t i = 0; i < combat_->unit_count(); ++i) {
        const ObjectId u = combat_->unit_id_at(i);
        if (!alive_unit(u) || !enemy(o.owner, combat_->owner(u))) continue;
        if (combat_->flags(u) & (combat::kUnitGarrisoned | combat::kUnitSkipTargeting)) continue;
        if (!target_filter(s, u)) continue;
        if (std::find(sp.victims.begin(), sp.victims.end(), u) != sp.victims.end()) continue;
        if (combat::distance_xy(me, combat_->position(u)) > radius) continue;
        out.push_back(u);
    }
    return static_cast<uint32_t>(out.size());
}

void AbilitySystem::lightning_targets(Obj& o, const SpecialAbilityDesc& s, ObjectId primary, std::vector<ObjectId>& out) {
    // 0x6fcd60: the primary, then per enemy player (list order) that player's objects within the radius of the primary
    // (ascending id) passing accepts, up to Max_Targets.
    out.clear();
    const auto cap = static_cast<size_t>(s.max_targets > 0 ? s.max_targets : 1);
    if (alive_unit(primary)) out.push_back(primary);
    if (!alive_unit(primary)) return;
    const Vec3 c = combat_->position(primary);
    const auto np = static_cast<int32_t>(combat_->player_count());
    for (int32_t p = 0; p < np && out.size() < cap; ++p) {
        if (!enemy(o.owner, p)) continue;
        for (size_t i = 0; i < combat_->unit_count() && out.size() < cap; ++i) {
            const ObjectId u = combat_->unit_id_at(i);
            if (u == primary || combat_->owner(u) != p) continue;
            if (combat::distance_xy(c, combat_->position(u)) > s.targets_radius) continue;
            if (!class_accepts(o, s, u, 0)) continue;
            out.push_back(u);
        }
    }
}

}  // namespace alamo::tactical::abilities
