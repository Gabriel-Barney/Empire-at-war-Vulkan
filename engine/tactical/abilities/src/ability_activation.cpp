#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"

#include <algorithm>

#include "alamo/core/dmath.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "classes/sensor_jamming.hpp"
#include "classes/stealth.hpp"

namespace alamo::tactical::abilities {

using combat::CombatSystem;

namespace {

bool forwards_to_special(uint32_t t) {
    // 2.5: re-check the gates, then forward to the special ability named by the record.
    switch (t) {
        case kForceWhirlwind:  // OI abilities: 0x3a1fb0 gates, then the special named by +0x88 (§2.1)
        case kStun:
        case kForceSight:
        case kLaserDefense:
        case kForceConfuse:
        case kClusterBomb:
        case kSensorJamming:
        case kDrainLife:
        case kBlast:
        case kShieldFlare: return true;
        default: return false;
    }
}

bool byte_only(uint32_t t) {
    // 2.5 "none": the work is done by the forwarded special ability; pure toggles of other modules.
    switch (t) {
        case kStickyBomb:
        case kTractorBeam:
        case kEnergyWeapon:
        case kLuckyShot:
        case kConcentrateFire:
        case kIonCannonShot:
        case kMaximumFirepower:
        case kSuperLaser: return true;
        default: return false;
    }
}

}  // namespace

// ================================================================================================
// Set_Unit_Ability_Active (0x38a350) and the per-type handlers (2.5)
// ================================================================================================

bool AbilitySystem::set_active(Obj& o, uint32_t t, bool on, uint32_t frame, ObjectId target) {
    if (o.dead || !has(o, t)) return false;
    const AbilityTypeInfo& in = info(t);
    if (on) {
        if (!can(o, t, false, true, frame)) return false;
        if (active_state(o, t) && t != kBarrage) return false;
    }
    // cmb3 t05 (TRU1_GRAVITY_FIELD §2, ABILITIES_HARDPOINTS §2.5 [H]): 0x38a350 has no case for FIRE_LOBBING_SUPERWEAPON (47); its default
    // returns false with nothing done (no handler, no active byte, no recharge, no event). The shot is command 25's alone. A
    // team container fails too: every forwarded member returns false, which fails the whole call (review).
    if (t == kFireLobbingSuperweapon) return false;
    // REMAINING_GAPS §5.3 [M]: JET_PACK (on) runs on the team itself with its target point - 0x3a38d0 reads the member's
    // record and moves the whole team; forwarding it to the members without a target would move nobody.
    if (o.is_container && !in.per_unit && !(t == kJetPack && on)) {
        // forwarded to every member that has it (target none); the container itself only goes on
        // for SPREAD_OUT.
        for (ObjectId m : o.members) {
            Obj* mo = obj(m);
            if (mo && !mo->dead && has(*mo, t)) set_active(*mo, t, on, frame, kNoObject);
        }
        if (t != kSpreadOut) return true;
    }
    handler(o, t, on, frame, target);
    if (in.mode == 1) o.active[t] = on ? 1 : 0;
    refresh_emitter(*this, o);
    sync_combat(o);
    event(on ? AbilityEventKind::Activated : AbilityEventKind::Deactivated, static_cast<uint8_t>(t), o.id, target, frame);
    return true;
}

void AbilitySystem::handler(Obj& o, uint32_t t, bool on, uint32_t frame, ObjectId target) {
    const UnitAbilityRecord* rec = record_of(o, t);
    switch (t) {
        case kDefend:
        case kTurbo:
        case kPowerToWeapons:
        case kSpoilerLock:
        case kLeechShields:  // 0x3a4250
            if (t == kDefend && o.combat_unit) combat_->force_regen_service(o.id);
            if (on) {
                start_active(o, t);
            } else if (!o.cd.recharging(t)) {
                deactivate_early(o, t, frame);
            }
            return;
        case kInterdict:
            interdict(o, on, frame);
            return;
        case kHunt:
        case kLure:
        case kAvoidDanger:
        case kDeployTroopers:
        case kSelfDestruct:  // 0x3a4070: the implementing behaviour on / off (OI abilities: HUNT, SELF_DESTRUCT, ...)
            if (on && locked(o)) return;  // switching on is refused while movement is locked (A1_READINGS §28.9)
            h_behavior(o, t, on, frame);
            return;
        case kMissileShield:
            if (on) {
                // 0x4261f0 always, then the lock with Disable_Movement (A1_READINGS §28.9). 0x4261f0 leaves every
                // coordinator (kStopLeave), so the first lock adopts: one draw (CU8K_T02_T06_RE §3 rule 6).
                stop_order(o.id, frame, kStopLeave);
                if (rec && rec->disable_movement) immobilize(o, +1, frame);
                start_active(o, t);
            } else {
                if (rec && rec->disable_movement) immobilize(o, -1, frame);
                start_recharge(o, t);
            }
            return;
        case kInvulnerability:  // countdown on / off only; effect = TAKE_DAMAGE_MULTIPLIER 0
            if (on) {
                start_active(o, t);
            } else {
                deactivate_early(o, t, frame);
            }
            return;
        case kSprint:
        case kStimPack:
            if (on && t == kStimPack && rec && o.combat_unit && rec->damage_percent_when_activated > 0.0f) {
                combat::DamageRequest r;
                r.victim = o.id;
                // s78n t12 review (HERO_CLASH §8.4.1: 0x3a9e30(V, 1, x, V)): the user is its own non-projectile source -
                // step 8 clears its incognito bit (so step 10 gives no CAUSE_DAMAGE and no diminishing firepower) and
                // step 16 reads its own Damage list and its owner's AI damage multiplier. [port] kill credit and the
                // damage record of the self hit stay sourceless (CombatSystem::take_damage_inner).
                r.source = o.id;
                r.kind = combat::kKindNormal;
                r.amount = rec->damage_percent_when_activated * combat_->max_health(o.id);
                combat_->take_damage(r, frame);
                event(AbilityEventKind::SelfDamage, static_cast<uint8_t>(t), o.id, kNoObject, frame);
            }
            if (on) {
                start_active(o, t);
            } else {
                deactivate_early(o, t, frame);
            }
            return;
        case kStealth:
        case kForceCloak:
            if (on) {
                start_active(o, t);
                if (rec && can(o, t, false, true, frame)) activate_by_name(o, rec->gui_name_crc, o.id, -1, frame, static_cast<uint8_t>(t));
            } else {
                start_recharge(o, t);
                if (o.stealthed) break_stealth(*this, o, frame);
            }
            return;
        case kFullSalvo:
            if (on) {
                start_active(o, t);
            } else {
                start_recharge(o, t);
            }
            return;
        case kFowRevealPing:  // fog follow-up (legacy docs/re/FOG_OF_WAR.md §3.3): the host spawns Spawned_Object_Type [M]
        case kTargetedInvulnerability:  // OI abilities: the instant-effect handler 0x3a3e20 (§2.1)
        case kAreaEffectStun:
        case kAreaEffectHeal:
        case kAreaEffectConvert:
        case kDistract:
        case kHarmonicBomb:
        case kUntargetedStickyBomb:
        case kWeakenEnemy:
            if (on) h_instant(o, t, target, frame);
            return;
        case kSpreadOut: h_spread_out(o, on, frame); return;   // OI abilities: 0x3a3500
        case kDeploy: h_deploy(o, on, frame); return;          // 0x3a1ce0
        case kBarrage: h_barrage(o, on, target, frame); return;  // 0x3a1930
        case kJetPack:                                          // 0x3a38d0
            if (on) h_jet_pack(o, target, frame);
            return;
        case kEjectVehicleThief:  // REMAINING_GAPS §5.1 (inline in 0x38a350)
            if (on) {
                start_recharge(o, t);  // with the countdown behaviour; the slot byte is written by set_active (M = 1)
                return;
            }
            h_eject_thief(o, frame);
            return;
        case kCaptureVehicle:  // §5.1: 18 off shares the eject code; 18 on has no handler here (generic below)
            if (!on) {
                h_eject_thief(o, frame);
                return;
            }
            break;
        case kRocketAttack:  // 0x3a3260: slot 11's active byte (M = 1) and the countdown [M: the rocket reader]
            if (on) {
                start_active(o, t);
            } else {
                deactivate_early(o, t, frame);
            }
            return;
        case kReplenishWingmen:  // 0x3a2970
            if (on) h_replenish(o, frame);
            return;
        case kDetonateRemoteBomb:  // 0x280ec0: the player's remote bombs detonate (serial order [port] for list order)
            if (on) {
                // LOB_SOLVER §3.5: every live bomb of the player whose type has Friendly_Damage_Amount F > 0. One
                // stuck to a garrisoned parent is skipped (stays armed); one stuck to an own unit first damages it (kind 1)
                // and the other members of its team container (kind 0x15) by F; then the detonation at the bomb.
                const auto find_bomb = [&](uint32_t serial) -> size_t {
                    for (size_t i = 0; i < combat_->projectile_count(); ++i)
                        if (combat_->projectile(i).serial == serial && combat_->projectile(i).alive) return i;
                    return combat_->projectile_count();
                };
                std::vector<RemoteBomb> keep;
                for (const RemoteBomb& b : remote_bombs_) {
                    if (b.player != o.owner) {
                        keep.push_back(b);
                        continue;
                    }
                    size_t i = find_bomb(b.serial);
                    if (i >= combat_->projectile_count()) continue;  // gone: dropped from the list
                    const combat::ProjectileView pv = combat_->projectile(i);
                    const float F = combat_->data().projectiles[pv.desc].friendly_damage_amount;
                    if (!(F > 0.0f)) {  // not a remote bomb type: never set off by this ability
                        keep.push_back(b);
                        continue;
                    }
                    const ObjectId parent = pv.stuck ? pv.stuck_to : kNoObject;
                    if (parent != kNoObject && combat_->has_unit(parent)) {
                        if (combat_->flags(parent) & combat::kUnitGarrisoned) {
                            keep.push_back(b);
                            continue;
                        }
                        if (alive_unit(parent) && combat_->owner(parent) == o.owner) {
                            auto hurt = [&](ObjectId v, uint8_t kind) {
                                combat::DamageRequest r;
                                r.victim = v;
                                r.amount = F;
                                r.kind = kind;
                                r.source = pv.shooter;
                                r.source_is_projectile = true;
                                r.projectile_target = pv.target;  // s78n t12 (HERO_CLASH §8.4.1 step 8)
                                r.projectile_desc = static_cast<int32_t>(pv.desc);
                                combat_->take_damage(r, frame);
                            };
                            hurt(parent, 1);
                            const Obj* po = obj(parent);
                            if (const Obj* team = po ? obj(po->container) : nullptr) {
                                const std::vector<ObjectId> members = team->members;  // copy: damage can change the list
                                for (const ObjectId m : members)
                                    if (m != parent && alive_unit(m)) hurt(m, 0x15);
                            }
                        }
                    }
                    i = find_bomb(b.serial);  // the damage may have spawned projectiles (death projectiles)
                    if (i < combat_->projectile_count()) combat_->detonate_projectile(i, frame);
                }
                remote_bombs_ = std::move(keep);
                start_recharge(o, t);
            }
            return;
        case kSwapWeapons: {
            // ABILITIES_HARDPOINTS 2.5 (inline): flips the weapon index obj +0x324 when the type has more than one weapon
            // set (Projectile_Types entries, combat UnitDesc::weapon_projectiles), on both on and off. [port] flip =
            // 0 <-> 1 (index != 0 -> 0); a team flips each combat member (the container has no weapon).
            bool any = false;
            auto flip = [&](ObjectId id) {
                if (!combat_->has_unit(id) || combat_->weapon_set_count(id) < 2) return;
                combat_->set_weapon_index(id, combat_->weapon_index(id) == 0 ? 1 : 0);
                any = true;
            };
            if (o.combat_unit) flip(o.id);
            else
                for (ObjectId m : o.members) flip(m);
            if (any) event(AbilityEventKind::EffectOn, static_cast<uint8_t>(t), o.id, target, frame);
            return;
        }
        case kDeploySquad:  // inline in 0x38a350 (ABILITIES_HARDPOINTS §2.5): reset SPAWN_SQUADRON, next-ready, recharge
            if (on && host_.squadron_deploy) {
                host_.squadron_deploy(o.id, frame, rec ? rec->recharge_seconds : 0.0f);
                start_recharge(o, t);
                return;
            }
            break;  // unset: the generic path below
        default: break;
    }
    if (byte_only(t)) return;
    if (forwards_to_special(t)) {
        if (on) {
            const bool ok = rec && can(o, t, false, true, frame) &&
                            activate_by_name(o, rec->gui_name_crc, target != kNoObject ? target : o.id, -1, frame,
                                             static_cast<uint8_t>(t));
            if (!ok) event(AbilityEventKind::Unhandled, static_cast<uint8_t>(t), o.id, target, frame);
        } else if (t == kSensorJamming) {
            start_recharge(o, t);
            for (SpecialState& sp : o.specials)
                if (sp.applied && desc(sp).cls == SpecialClass::SensorJamming) remove_special(o, sp, frame);
        }
        return;
    }
    // Remaining types (land instant effects 0x3a3e20, jet pack, rockets, ...): no behaviour here.
    // [port] the countdown still runs so the button recharges: active phase if any, else recharge.
    event(AbilityEventKind::Unhandled, static_cast<uint8_t>(t), o.id, target, frame);
    if (on && rec) {
        if (rec->expiration_seconds > 0.0f) {
            start_active(o, t);
        } else {
            start_recharge(o, t);
        }
    }
}

void AbilitySystem::interdict(Obj& o, bool on, uint32_t frame) {
    // 0x3a2240 [M]
    const UnitAbilityRecord* rec = record_of(o, kInterdict);
    if (on) {
        if (o.gravity_well_destroyed) return;
        start_active(o, kInterdict);
        if (rec && rec->disable_movement) {  // stop (0x4261f0), then lock: the lock alone freezes nothing (§28.9)
            stop_order(o.id, frame, kStopLeave);  // 0x4261f0 leaves every coordinator; the first lock adopts
            immobilize(o, +1, frame);
        }
        event(AbilityEventKind::InterdictOn, kInterdict, o.id, kNoObject, frame);
        if (cfg_.mode == GameMode::Space && !o.interdicting) {
            // OI abilities (TACTICAL_GAPS §1.5 [H]; relation test 0x2824d0 [M: enemies]): a permanent entry keyed by
            // (owner type name, "INTERDICT") in the list +0x180 of every enemy player, player-list order.
            o.interdicting = 1;
            for (int32_t p = 0; p < static_cast<int32_t>(combat_->player_count()); ++p)
                if (combat_->is_enemy(o.owner, p)) source_entries_.push_back(SourceEntry{p, o.id, desc(o).name_crc, kSourceInterdict});
        }
    } else {
        if (o.interdicting || active_state(o, kInterdict)) {
            o.interdicting = 0;
            const ObjectId id = o.id;
            source_entries_.erase(std::remove_if(source_entries_.begin(), source_entries_.end(),
                                                 [id](const SourceEntry& e) { return e.source == id && e.kind == kSourceInterdict; }),
                                  source_entries_.end());
            if (rec && rec->disable_movement) immobilize(o, -1, frame);  // [M]
            event(AbilityEventKind::InterdictOff, kInterdict, o.id, kNoObject, frame);
        }
    }
}

// ================================================================================================
// countdown (2.6)
// ================================================================================================

void AbilitySystem::update_countdown(Obj& o, uint32_t frame) {
    if (!desc(o).countdown || o.dead) return;
    const auto delta = static_cast<int32_t>(frame - o.cd.last_update);
    o.cd.last_update = frame;
    for (uint32_t t = 0; t < kAbilitySlots; ++t) {
        if (o.cd.phase[t] == 0) {
            if (o.cd.counter[t] > 0) {
                o.cd.counter[t] = std::max<int32_t>(0, o.cd.counter[t] - delta);
                if (o.cd.counter[t] == 0 && can(o, t, true, true, frame))
                    event(AbilityEventKind::Ready, static_cast<uint8_t>(t), o.id, kNoObject, frame);
            }
        } else if (o.cd.counter[t] < o.cd.maximum[t]) {  // [port] expiry fires once (X = 0 types stay at max)
            // in 64 bits, so a maximum near INT32_MAX (a huge mod duration) cannot overflow before the clamp
            o.cd.counter[t] = static_cast<int32_t>(std::min<int64_t>(int64_t{o.cd.counter[t]} + delta, o.cd.maximum[t]));
            if (o.cd.counter[t] == o.cd.maximum[t]) expire(o, t, frame);
            if (o.dead) return;
        }
    }
}

void AbilitySystem::expire(Obj& o, uint32_t t, uint32_t frame) {
    // 0x42f460: X = 1 -> Set_Unit_Ability_Active(team leader or self, off), phase 0, recharge.
    if (info(t).auto_deactivate) {
        Obj* target = &o;
        if (o.container != kNoObject && !info(t).per_unit)
            if (Obj* c = obj(o.container)) target = c;
        const ObjectId oid = o.id;
        set_active(*target, t, false, frame, kNoObject);
        Obj* self = obj(oid);
        if (!self) return;
        self->cd.phase[t] = 0;
        start_recharge(*self, t);
        event(AbilityEventKind::Ended, static_cast<uint8_t>(t), oid, kNoObject, frame);
        return;
    }
    event(AbilityEventKind::Ended, static_cast<uint8_t>(t), o.id, kNoObject, frame);
}

}  // namespace alamo::tactical::abilities
