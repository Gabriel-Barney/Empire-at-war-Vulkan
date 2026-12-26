#include <algorithm>
#include <array>

#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/category_reduce.hpp"

namespace alamo::tactical::abilities {

using combat::CombatSystem;
using combat::ModList;

// ================================================================================================
// event-driven classes (TACTICAL_COMBAT §4.3 / §5.4, TACTICAL_GAPS §2.3.11, §7.3, §7.4)
// ================================================================================================

bool AbilitySystem::aura_target(const Obj& src, uint32_t di, const Obj& t) const {
    // CombatBonusAbilityClass accept vf +0x28 (0x6f4bf0, TACTICAL_COMBAT §5.4.3 item 4), in order. s78n t04:
    // Enhance_Defense no longer comes here (its accept is the constant-false stub; §5.4.4 item 3c, enhance_defense_apply).
    const SpecialAbilityDesc& s = data_->specials[di];
    if (s.cls != SpecialClass::CombatBonus) return false;
    if (!t.combat_unit || t.dead || !alive_unit(t.id)) return false;
    // 1. the target filter 0x48e290 always runs (§5.4.1: types, then categories - an empty mask rejects, then excluded
    //    types); with no filter tags the aura affects no unit.
    if (!target_filter(s, t.id)) return false;
    // 2. owner: with Specific_Faction resolved (+0x1c0, s78n t04, §5.4.4 item 3a) the target owner's faction (player
    //    +0x68) must equal it and the ally test is skipped [port: an owner without a known faction fails]; else the target
    //    is allied with the source's owner (0x39a230: relation == 0, own player included; a neutral player is not
    //    allied). Apply_To_All_Allies is not read here.
    const int32_t sf = di < specific_faction_.size() ? specific_faction_[di] : -1;
    if (sf >= 0) {
        if (!host_.player_faction || host_.player_faction(t.owner) != sf) return false;
    } else if (!friendly(src.owner, t.owner)) {
        return false;
    }
    // 3. the target's type is neither the source type's Unique_Ground_Unit (+0x1b60) nor Unique_Space_Unit (+0x1b50).
    const AbilityObjectDesc& sd = data_->objects[src.desc];
    const int32_t ot = combat_->data().units[combat_->desc_index(t.id)].object_type;
    if (ot >= 0 && (ot == sd.unique_ground_type || ot == sd.unique_space_type)) return false;
    // 4. (the targeting data pack is created on demand in the port)
    return true;
}

void AbilitySystem::enhance_defense_apply(Obj& src, SpecialState& sp, uint32_t frame) {
    // s78n t04 (TACTICAL_COMBAT §5.4.4 item 3c, EnhanceDefenseAbilityClass apply 0x6fa920, reached only from SAP init at
    // the source's creation - apply_automatic): one permanent entry {Enhancement_Percentage, keyed by Stacking_Category,
    // source = S} appended to list 0 (defense) of the player's tactical ModifierSet, for p = the owner (a neutral owner ->
    // the battle's defender through AbilityHost::defense_player; -1 -> nothing), or with Apply_To_All_Allies for every
    // player whose relation to p is 0 (p included, player order). Never removed: not at the source's death or removal,
    // not by an abilities-disabled cancel (the apply registers no target), so `applied` stays 0 and `aura` marks the one
    // insert of this source (a second apply adds nothing [port]). The reader is every list-0 read of the player's objects
    // (Gather_Modifiers merges the player set; max-then-sum per category, the 0.75 cap of list 0), so the version bump of
    // the player's set invalidates their cached reductions (CombatSystem::ensure_cache). The validate 0x6fb080 sets a
    // negative Enhancement_Percentage to 0.
    if (sp.aura || src.dead) return;
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    const int32_t p = host_.defense_player ? host_.defense_player(src.owner) : src.owner;
    const auto np = static_cast<int32_t>(combat_->player_count());
    if (p < 0 || p >= np) return;
    sp.aura = 1;
    const float v = std::max(s.bonus[static_cast<size_t>(ModList::Defense)], 0.0f);
    const uint32_t crc = desc(src).name_crc;  // the CRC of S's type name (type +0x120)
    for (int32_t i = 0; i < np; ++i) {
        if (i != p && !(s.apply_to_all_allies && friendly(i, p))) continue;
        combat_->insert_player_modifier(i, ModList::Defense, s.stacking_category, v, combat::kPermanent, crc, src.id);
    }
    event(AbilityEventKind::EffectOn, sp.trigger, src.id, kNoObject, frame);  // the presentation 0x48e4d0
}

void AbilitySystem::aura_give(const Obj& src, const SpecialAbilityDesc& s, ObjectId target) {
    // CombatBonusAbilityClass::vf30 (0x6f42d0): one APPEND insert per non-zero field into the target object's set,
    // stacking category = Stacking_Category, source = the ability's owner, permanent. Health: current += new max - old.
    if (!combat_->modifiers_of(target)) return;
    const float before = combat_->max_health(target);
    bool health = false;
    for (uint32_t l = 0; l < combat::kModListCount; ++l) {
        const float v = s.bonus[l];
        if (v == 0.0f) continue;
        combat_->insert_unit_modifier(target, static_cast<ModList>(l), s.stacking_category, v, combat::kPermanent, s.name_crc,
                                      src.id);
        health = health || l == static_cast<uint32_t>(ModList::MaxHealth);
    }
    if (health) {
        combat_->modifier(target, ModList::MaxHealth);  // refresh the cached reduction
        const float after = combat_->max_health(target);
        combat_->set_health(target, combat_->health(target) + (after - before));
    }
}

void AbilitySystem::aura_on(Obj& src, SpecialState& sp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    if (sp.aura || src.dead) return;
    sp.aura = 1;
    sp.applied = 1;
    const auto np = static_cast<int32_t>(combat_->player_count());
    switch (s.cls) {
        case SpecialClass::CombatBonus:
            // s78n t04 (§5.4.4 item 3b, Create_Object 0x29f810): the new source offers its aura to every existing object
            // but itself, unless its type has Apply_Special_Ability_To_Self_On_Creation (+0xe8).
            for (Obj& t : objs_)  // ascending id
                if ((t.id != src.id || desc(src).apply_self_on_creation) && aura_target(src, sp.desc, t))
                    aura_give(src, s, t.id);
            break;
        case SpecialClass::BattlefieldModifier:
            // 0x6f10b0 (apply): cu8g t05 (CU8F_T04_T06_RE §3.3 [H]): Reverse_Application_Logic swaps apply and remove, for
            // the float lists and the reveal list as for the Enable_* gate lists.
            modifier_entries(src, sp.desc, s, !s.reverse_logic);
            break;
        case SpecialClass::BasePower:  // 0x6efaf0: every player allied to the source (owner included), keyed by it
            // s78n t07 (TACTICAL_GAPS §7.3): allied = 0x39a2c0, relation 0 (`friendly`); a neutral player gets no power.
            for (int32_t p = 0; p < np; ++p)
                if (friendly(src.owner, p)) combat_->add_base_power(p, src.id);
            break;
        case SpecialClass::Weatherproof:  // 0x711720: false, permanent; all allies with Apply_To_All_Allies [M faction flag]
            // s78n t07 (TACTICAL_GAPS §7.4): "allied to the owner" = relation 0 (`friendly`); [port] the faction +0x20a8
            // flag [M] is not read.
            for (int32_t p = 0; p < np; ++p)
                if (p == src.owner || (s.apply_to_all_allies && friendly(src.owner, p)))
                    source_entries_.push_back(SourceEntry{p, src.id, s.name_crc, 2});
            break;
        case SpecialClass::GarrisonUpgrade:  // apply 0x6ffc60, only in a skirmish (0x6ffdb0)
            // The owner, or with Apply_To_All_Allies (+0x178) every player allied with it (0x2823e0, relation 0), index order.
            if (cfg_.skirmish && host_.garrison_types)
                for (int32_t p = 0; p < np; ++p)
                    if (p == src.owner || (s.apply_to_all_allies && friendly(src.owner, p))) host_.garrison_types(p, s.garrison_types, true);
            break;
        case SpecialClass::RetreatPrevention:  // the interdict list of the enemy players [M]
            for (int32_t p = 0; p < np; ++p)
                if (enemy(src.owner, p)) source_entries_.push_back(SourceEntry{p, src.id, s.name_crc, 1});
            break;
        case SpecialClass::EnableAbility:  // 0x6f8fb0 [M]: the named special for the owner / all allies
            // s78n t07 (TACTICAL_GAPS §2 table): [port] "allies" read as relation 0 (`friendly`) like the other per-player
            // writers; 0x6f8fb0's own test is not traced [M].
            for (int32_t p = 0; p < np; ++p)
                if (p == src.owner || (s.apply_to_all_allies && friendly(src.owner, p))) set_special_enabled(p, s.ability_name_crc, true);
            break;
        default: break;
    }
    event(AbilityEventKind::EffectOn, sp.trigger, src.id, kNoObject, frame);
}

void AbilitySystem::aura_off(Obj& src, SpecialState& sp, uint32_t frame) {
    if (!sp.aura) return;
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    sp.aura = 0;
    sp.applied = 0;
    const auto np = static_cast<int32_t>(combat_->player_count());
    switch (s.cls) {
        case SpecialClass::CombatBonus:  // Enhance_Defense's entries are never removed
            for (Obj& t : objs_) {
                if (!t.combat_unit || !combat_->has_unit(t.id)) continue;
                if (combat_->remove_unit_modifiers(t.id, src.id, s.name_crc) == 0) continue;
                combat_->modifier(t.id, ModList::MaxHealth);
                const float mh = combat_->max_health(t.id);  // [M] health clamped to the new maximum
                if (combat_->health(t.id) > mh) combat_->set_health(t.id, mh);
            }
            break;
        case SpecialClass::BattlefieldModifier:
            // 0x6f17d0 (remove); with Reverse_Application_Logic it pushes (§3.3).
            modifier_entries(src, sp.desc, s, s.reverse_logic);
            break;
        case SpecialClass::BasePower:  // 0x6eff70
            for (int32_t p = 0; p < np; ++p) combat_->remove_base_power(p, src.id);
            break;
        case SpecialClass::Weatherproof:
        case SpecialClass::RetreatPrevention:
            source_entries_.erase(std::remove_if(source_entries_.begin(), source_entries_.end(),
                                                 [&](const SourceEntry& e) { return e.source == src.id && e.crc == s.name_crc; }),
                                  source_entries_.end());
            break;
        case SpecialClass::EnableAbility:
            for (int32_t p = 0; p < np; ++p)
                if (p == src.owner || (s.apply_to_all_allies && friendly(src.owner, p))) set_special_enabled(p, s.ability_name_crc, false);
            break;
        case SpecialClass::GarrisonUpgrade:  // remove 0x6ffe30, the same players (allies as they are now)
            if (cfg_.skirmish && host_.garrison_types)
                for (int32_t p = 0; p < np; ++p)
                    if (p == src.owner || (s.apply_to_all_allies && friendly(src.owner, p))) host_.garrison_types(p, s.garrison_types, false);
            break;
        default: break;
    }
    (void)frame;  // remove_special raises Ended
}

void AbilitySystem::auras_unit_added(Obj& n, uint32_t /*frame*/) {
    // Apply-on-unit-add (vf18): every live aura source (ascending id) gives its bonus to the new unit when it matches.
    if (!n.combat_unit) return;
    for (const Obj& src : objs_) {
        if (src.dead || src.id == n.id) continue;
        for (const SpecialState& sp : src.specials) {
            if (!sp.aura) continue;
            const SpecialAbilityDesc& s = data_->specials[sp.desc];
            if (s.cls == SpecialClass::CombatBonus && aura_target(src, sp.desc, n)) aura_give(src, s, n.id);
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
