#include "ability_classes_internal.hpp"

namespace alamo::tactical::abilities {

using combat::DamageRequest;
using combat::HardpointKind;
using namespace class_detail;

// ================================================================================================
// update (vf4, at the class interval)
// ================================================================================================

void AbilitySystem::class_update(Obj& o, SpecialState& sp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    if (const ClassRules* rules = class_rules(s.cls)) {
        ClassCall c{*this, o, sp, s, frame};
        if (rules->update) rules->update(c);
        return;
    }
    const uint32_t fps = cfg_.fps;
    const Vec3 me = position(o);
    switch (s.cls) {
        case C::SuperLaser: {  // 2.3.9 update 0x715450 (CU8F_T04_T06_RE §3.4)
            const bool running = o.cd.phase[kSuperLaser] == 1 && o.cd.counter[kSuperLaser] < o.cd.maximum[kSuperLaser];
            const bool ended = !running && desc(o).countdown && o.cd.maximum[kSuperLaser] > 0;
            // Fire_Continuation (vf13 0x7151c0, the target link dropped [M: the target is gone]): SAP +0x308 := NOW +
            // int(FPS x Fire_Continuation). [port] taken when the update finds the target dead.
            if (sp.frames < 0 && !alive_unit(sp.target)) {
                // the add wraps like the machine's (no signed overflow for a huge Fire_Continuation)
                sp.frames = static_cast<int32_t>(frame + static_cast<uint32_t>(std::max(0, frames_of(s.fire_continuation, fps))));
                sp.counter = 0;  // the TSW target no longer resolves: no more turning
            }
            if (sp.frames >= 0) {
                // No-target branch: not fired yet or 55 no longer active -> finish; fired and +0x308 <= NOW -> finish
                // (+0x308 := -1); else the beam is drawn to the remembered point (presentation) - no damage.
                if (sp.phase < 2 || ended || frame >= static_cast<uint32_t>(sp.frames)) {
                    sp.frames = -1;
                    remove_special(o, sp, frame);
                }
                return;
            }
            if (!range_ok(o, s, sp.target)) {  // [port] the target left range (TACTICAL_GAPS §2.3.9)
                remove_special(o, sp, frame);
                return;
            }
            if (sp.phase == 0) {
                // Face_Target with TACTICAL_SUPER_WEAPON: turn (while facing is on), then after Fire_Delay the cone gate.
                if (sp.counter) super_laser_turn(o, s, sp.target);
                if (frame < sp.next || !super_laser_in_cone(o, s, sp.target)) return;
                sp.phase = 1;  // inside the cone: the attack clip starts (+0x301 := 1) and the turning stops
                sp.counter = 0;
                sp.cooldown = static_cast<int32_t>(frame);
                // §4.14: type 5, index Attack_Anim_Sub_Index, one-shot (parks at its end)
                play_anim(o, kAnimAttack, {}, static_cast<uint32_t>(std::max(0, s.anim_sub_index)), false, 1.0f, kAnimStay, frame, 0.0f,
                          true);
            }
            if (sp.phase == 1 && frame >= sp.next &&
                static_cast<float>(frame - static_cast<uint32_t>(sp.cooldown)) *
                        clip_timing(o.id, kAnimAttack, {}, static_cast<uint32_t>(std::max(0, s.anim_sub_index))).rate >=
                    static_cast<float>(s.fire_frame)) {  // after Fire_Delay, Fire_Frame on the sub-index clip (§4.13 / §4.14)
                sp.phase = 2;
                start_active(o, kSuperLaser);  // 55's active countdown
            }
            if (sp.phase == 2) {
                const bool still = o.cd.phase[kSuperLaser] == 1 && o.cd.counter[kSuperLaser] < o.cd.maximum[kSuperLaser];
                if (!still && desc(o).countdown && o.cd.maximum[kSuperLaser] > 0) {
                    remove_special(o, sp, frame);
                    return;
                }
                DamageRequest r;  // every frame while it runs
                r.victim = sp.target;
                r.amount = s.damage_per_frame;
                r.kind = combat::kKindNormal;
                r.source = o.id;
                combat_->take_damage(r, frame);
            }
            return;
        }

        case C::LeechShields: {  // vf4 0x717d60: shield drained by SDPS / FPS while Can_Activate(58), in range, accepted
            sp.counter = dec_wrap(sp.counter);
            if (!can(o, kLeechShields, false, true, frame) || !alive_unit(sp.target) || !range_ok(o, s, sp.target) ||
                !accepts(o, s, sp.target, frame) || sp.counter <= 0) {
                remove_special(o, sp, frame);
                return;
            }
            // [port] the drain sets the shield directly; 0x549ac0's depleted-shield lockout stamp is not applied.
            const float sh = combat_->shield(sp.target) - s.damage_per_second / static_cast<float>(fps);
            combat_->set_shield(sp.target, sh > 0.0f ? sh : 0.0f);
            if (!(sh > 0.0f)) remove_special(o, sp, frame);
            return;
        }

        case C::Blast: {
            if (sp.phase == 0) {
                sp.counter = dec_wrap(sp.counter);
                if (sp.counter > 0) return;
                // update 0x71c190 at 0: charging particle destroyed, "charged" mesh + particle, counter := -K (K = the
                // WEAPON_SPECIAL hard points, 0x397c10). Fire_At then lets only those fire, x Damage_Multiplier, each
                // shot counting up to 0 (fire_gate / fire_done).
                sp.phase = 1;
                sp.counter = o.combat_unit ? -static_cast<int32_t>(combat_->live_hardpoints(o.id, HardpointKind::WeaponSpecial)) : 0;
                event(AbilityEventKind::EffectOn, kBlast, o.id, kNoObject, frame);
                if (sp.counter == 0) remove_special(o, sp, frame);  // no special hard point: normal fire resumes at once
            }
            return;
        }

        case C::ForceCloak:  // as Stealth (0x592e80)
            if (!o.stealthed) {
                sp.applied = 0;
                return;
            }
            o.stealth_frames = dec_wrap(o.stealth_frames);
            if (o.stealth_frames <= 0) {
                remove_special(o, sp, frame);
                return;
            }
            detect(o, frame);
            refresh_stealth_flag(o, frame);
            return;

        case C::Hack:
        case C::Repair:
        case C::TacticalBribe: {  // at the animation end: Hack / Bribe change the target's owner (and its container's)
            if (frame < sp.next) return;
            if (alive_unit(sp.target)) {
                if (s.cls == C::Repair) {
                    combat_->set_health(sp.target, combat_->max_health(sp.target));  // [M] the repair effect
                } else if (Obj* t = obj(sp.target)) {
                    change_owner(*t, o.owner, frame);
                    if (s.cls == C::TacticalBribe) t->bribed = 1;  // #475: obj +0x3cc := 1 after the convert (0x5b07c0) [H]
                    // cu8l t02 (CU8K_T02_T06_RE §2 row 0x5b0c8a): the bribe holds the bribed object after the owner change
                    // [M: or its team container]
                    if (s.cls == C::TacticalBribe) stop_order(sp.target, frame, kStopHold);
                }
            }
            // cu8l t02 (CU8K_T02_T06_RE §3 row 0x48cecb, rule 7): Hack / Repair release the user at their end (0x48ce70:
            // leave the coordinator, adopt): the user, or its team container for a squad member (one draw). [port] a
            // stop-and-hold (the user has stood still since the apply's stop).
            if (s.cls != C::TacticalBribe) stop_order(o.container != kNoObject ? o.container : o.id, frame, kStopHold);
            remove_special(o, sp, frame);
            return;
        }

        case C::MaximumFirepower: {
            const bool running = o.cd.phase[kMaximumFirepower] == 1 && o.cd.counter[kMaximumFirepower] < o.cd.maximum[kMaximumFirepower];
            if (!alive_unit(sp.target) || (!running && o.cd.maximum[kMaximumFirepower] > 0)) remove_special(o, sp, frame);
            return;
        }

        case C::Cable: {
            // r3g t04 (CableAttackAbility service 0x6f2d50, states 3 / 4 / 5; interval 1). [port] the cable render object and
            // its end points are not modelled. The effect ends when the user or the walker is gone (or by
            // Terminate_Effect_On_Move_Command), or when the user stops circling while the cable drops / pulls (#44 t03).
            if (!alive_unit(sp.target) || o.dead) {
                remove_special(o, sp, frame);
                return;
            }
            // #44 t03 (0x6f3180 read 2026-11-23 [H]): each drop / pull service first checks the user's locomotor; one that
            // is not circling (state 0x26) ends the cable (0x6f2a30, state 7: no trip, no hold). A user without a
            // locomotor skips the check; the wrapping (0x6f3800) has none.
            if (sp.phase == kCablePulling && host_.circling && !host_.circling(o.id)) {
                remove_special(o, sp, frame);
                return;
            }
            if (sp.phase == kCablePulling) {  // 0x6f3180: +1 per service; at Drop + Pull the wrapping starts (counter 0)
                sp.counter += 1;
                if (static_cast<float>(sp.counter) >= s.cable_drop_phase + s.cable_pull_phase) {
                    if (host_.cable_stop_circling) host_.cable_stop_circling(o.id);  // #266: Stop_Circling (vf +0x280)
                    sp.phase = kCableWrapping;
                    sp.counter = 0;
                }
                return;
            }
            if (sp.phase == kCableWrapping) {  // 0x6f3800: +1 per service; past 30 the walker trips or is held
                sp.counter += 1;
                if (sp.counter <= 30) return;
                Obj* t = obj(sp.target);
                // Stopped = locomotor speed <= 0 and no path left (0x556840 <= 0.0001) [port: the movement host's moving
                // test]: held for max(int(Paralyze_Phase_Duration), 70) services, stopped and locked.
                if (t && !moving(*t)) {
                    sp.phase = kCableParalyzed;
                    sp.counter = std::max(static_cast<int32_t>(s.cable_paralyze_phase), 70);
                    stop_order(sp.target, frame);  // 0x3a9880
                    if (t->cable_holds++ == 0) lock_pair(*t, kLockCable, true, frame);
                    return;
                }
                // Still walking: the trip. Take_Damage(kind 8 Damage_Cable_Attack, its current hull health, source = the
                // user): the walker dies through its Damage_Cable_Attack clone (CA_Die), or key 11 when deployed (S9 §1.2).
                DamageRequest r;
                r.victim = sp.target;
                r.amount = combat_->health(sp.target);
                r.kind = kKindCableAttack;
                r.source = o.id;
                remove_special(o, sp, frame);  // state 6: the cable fades (End_Effect, 0x48e920)
                combat_->take_damage(r, frame);
                return;
            }
            if (sp.phase == kCableParalyzed) {  // state 5: -1 per service; below 1 unlock and end
                sp.counter = dec_wrap(sp.counter);
                if (sp.counter < 1) remove_special(o, sp, frame);
            }
            return;
        }

        case C::CorruptSystems: {  // the victim's CORRUPT_SYSTEMS behaviour: shield drain per second, expiry
            sp.counter = dec_wrap(sp.counter);
            if (alive_unit(sp.target)) {
                const float sh = combat_->shield(sp.target) - s.damage_per_second / static_cast<float>(fps);
                combat_->set_shield(sp.target, sh > 0.0f ? sh : 0.0f);
            }
            if (sp.counter <= 0 || !alive_unit(sp.target)) remove_special(o, sp, frame);
            return;
        }

        case C::FlameThrower: {  // after the delay: per frame each enemy in range inside the cone [M]
            if (frame < sp.next) return;
            // r3h t06 (PersonalFlameThrowerAbility update 0x705e50): the flaming starts with FLAME_ATTACK (0x2d), index 0,
            // loop, blend 0.2, speed 1; nothing is played at the end (the release 0x7060e0 only unholds). [port] at the first
            // flame update (retail: once the turn toward the target is within 0.1 rad).
            if (sp.counter == std::max(1, frames_of(s.duration_secs, fps))) queue_play(o.id, kAnimFlameAttack, 0, true, 0.2f, 1.0f, frame);
            sp.counter = dec_wrap(sp.counter);
            const Vec3 f = o.combat_unit ? combat_->facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
            // mcx4 (MCX4_T10_RE_ANSWERS §15, damage helper 0x705590): elapsed = Fire_Time_In_Secs - frames left / FPS; the
            // ability's own target is hit only once elapsed > Damage_Delay_In_Secs, other objects in the cone every frame;
            // per frame Damage_Amount / ((Fire_Time_In_Secs - Damage_Delay_In_Secs) x FPS). [port] A delay >= the fire
            // time spreads the amount over the fire time instead of dividing by <= 0.
            const float elapsed = s.duration_secs - static_cast<float>(sp.counter) / static_cast<float>(fps);
            const float span = s.duration_secs - s.flame_damage_delay;
            const float per = span > 0.0f ? s.damage_amount / (span * static_cast<float>(fps))
                                          : s.damage_amount / static_cast<float>(std::max(1, frames_of(s.duration_secs, fps)));
            const bool target_due = elapsed > s.flame_damage_delay;
            for (size_t i = 0; i < combat_->unit_count(); ++i) {
                const ObjectId u = combat_->unit_id_at(i);
                if (!alive_unit(u) || !enemy(o.owner, combat_->owner(u))) continue;
                if (u == sp.target && !target_due) continue;
                const Vec3 up = combat_->position(u);
                if (combat::distance_xy(me, up) > s.max_range) continue;
                if (!facing_within(f, me, up, 0.5f * s.damage_arc)) continue;
                DamageRequest r;
                r.victim = u;
                r.amount = per;
                r.kind = combat::kKindFire;
                r.source = o.id;
                combat_->take_damage(r, frame);
                if (o.dead) return;
            }
            if (sp.counter <= 0) remove_special(o, sp, frame);
            return;
        }

        case C::ShieldFlare: {  // shield-scaled Take_Damage(kind 1) capped by Max_Damage_Per_Victim within Damage_Radius
            if (frame < sp.next) return;
            const float frac = o.combat_unit ? combat_->shield_fraction(o.id) : 0.0f;
            const float amount = s.max_damage_per_victim * frac;  // [inferred: scaled by the owner's shield fraction]
            for (size_t i = 0; i < combat_->unit_count(); ++i) {
                const ObjectId u = combat_->unit_id_at(i);
                if (!alive_unit(u) || !enemy(o.owner, combat_->owner(u))) continue;
                if (combat::distance3(me, combat_->position(u)) > s.damage_range) continue;
                DamageRequest r;
                r.victim = u;
                r.amount = amount;
                r.kind = combat::kKindNormal;
                r.source = o.id;
                combat_->take_damage(r, frame);
                if (o.dead) return;
            }
            if (o.combat_unit) combat_->set_shield(o.id, 0.0f);
            remove_special(o, sp, frame);
            return;
        }
        default: return;
    }
}

}  // namespace alamo::tactical::abilities
