#include "ability_classes_internal.hpp"

namespace alamo::tactical::abilities {

using combat::DamageRequest;
using combat::HardpointKind;
using combat::ModList;
using namespace class_detail;

// ================================================================================================
// apply (vf30)
// ================================================================================================

bool AbilitySystem::class_apply(Obj& o, SpecialState& sp, ObjectId target, int32_t hp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    if (const ClassRules* rules = class_rules(s.cls)) {
        ClassCall c{*this, o, sp, s, frame};
        return rules->apply && rules->apply(c, target, hp);
    }
    const uint32_t fps = cfg_.fps;
    const Vec3 me = position(o);
    auto chance_roll_lt = [&](float chance) { return draw_unit() < chance; };
    switch (s.cls) {
        case C::SuperLaser: {  // 2.3.9; apply 0x714fa0 (CU8F_T04_T06_RE §3.4)
            if (!alive_unit(target) || !range_ok(o, s, target) || !has(o, kSuperLaser)) return false;
            sp.applied = 1;
            sp.target = target;
            sp.next = frame + static_cast<uint32_t>(std::max(0, frames_of(s.fire_delay, fps)));  // SAP +0x304
            sp.frames = -1;  // SAP +0x308: no continuation
            o.active[kSuperLaser] = 1;
            sync_combat(o);
            // SuperLaser state: phase 0 = clip not started (+0x301 = 0), 1 = clip running, 2 = fired (+0x300); counter =
            // the TSW "facing on" (+0x54); cooldown = the clip's start frame; frames = the continuation end (-1 none).
            if (desc(o).tactical_super_weapon && s.face_target) {
                sp.phase = 0;  // the TSW pack gets the target and Turn_Rate, facing on; the clip waits for the cone
                sp.counter = 1;
            } else {
                sp.phase = 1;  // type 5 / Attack_Anim_Sub_Index at once
                sp.counter = 0;
                sp.cooldown = static_cast<int32_t>(frame);
                play_anim(o, kAnimAttack, {}, static_cast<uint32_t>(std::max(0, s.anim_sub_index)), false, 1.0f, kAnimStay, frame, 0.0f,
                          true);
            }
            event(AbilityEventKind::EffectOn, kSuperLaser, o.id, target, frame);
            return true;
        }

        case C::LeechShields: {  // vf30 0x7177a0 (REMAINING_GAPS §5.6): needs 58 (a live WEAPON_SPECIAL hardpoint), in range
            if (!alive_unit(target) || !range_ok(o, s, target) || !can(o, kLeechShields, false, true, frame)) return false;
            sp.applied = 1;
            sp.target = target;
            o.active[kLeechShields] = 1;  // 58 on
            // Damage_Multiplier: a PERMANENT entry (replace by source 0x3fe810) in the owner's OWN set, list 1 "damage
            // dealt", stacking category 0, keyed by the ability [M: source key = the ability name CRC]: all damage the
            // owner deals is x (1 + m) while draining.
            if (o.combat_unit)
                combat_->set_unit_modifier(o.id, ModList::Damage, 0, s.damage_multiplier, combat::kPermanent, s.name_crc, o.id);
            sp.counter = frames_of(s.duration_secs, fps);
            start_recharge(o, kLeechShields);
            event(AbilityEventKind::EffectOn, kLeechShields, o.id, target, frame);
            return true;
        }

        case C::Blast: {  // apply 0x71c0b0 (REMAINING_GAPS §5.5): counter := int(FPS x Charge_Up_Seconds), Fire_At gated
            sp.applied = 1;
            sp.counter = frames_of(s.charging_time, fps);
            sp.phase = 0;
            start_recharge(o, kBlast);
            // s78n t12 (HERO_CLASH §8.4.2): the apply's last step sets +0x3a1 |= 0x10 on the user - the same incognito
            // bit as the vehicle thief's. Blast never clears it (no remove override, nothing in the update): it goes
            // only through Take_Damage (§8.4.1) or MaximumFirepower's end.
            if (o.combat_unit) combat_->set_flag(o.id, combat::kUnitIncognito, true);
            event(AbilityEventKind::EffectOn, kBlast, o.id, kNoObject, frame);
            return true;
        }

        case C::ForceCloak: {  // stealth as Stealth_Ability with unit ability 54's Expiration_Seconds; cancels Earthquake
            for (SpecialState& q : o.specials)
                if (q.applied && data_->specials[q.desc].cls == C::Earthquake) class_remove(o, q, frame);
            if (!sp.trigger) sp.trigger = kForceCloak;
            const UnitAbilityRecord* r = record_of(o, kForceCloak);
            const float e = r ? r->expiration_seconds : 0.0f;
            float f = 1.0f + player_reduce(o.owner, static_cast<uint8_t>(PlayerList::StealthDuration));
            if (f <= 0.0f) f = 1.0f;
            o.stealth_frames = trunc_i32(static_cast<float>(fps) * f * e);
            o.stealthed = 1;
            o.last_detected = 0;
            if (o.combat_unit) combat_->clear_targets(o.id);
            sp.applied = 1;
            sp.target = o.id;
            refresh_stealth_flag(o, frame);
            event(AbilityEventKind::StealthOn, kForceCloak, o.id, kNoObject, frame);
            return true;
        }

        case C::Hack:
        case C::Repair:
        case C::TacticalBribe: {  // the acting member (Team_Member_With_Ability) faces the target; animation 0x5a
            // Tactical_Bribe's range (0x5b07c0, TACTICAL_COMBAT §5.4.2) for a squad member X with container T:
            // in range of T (R + 10) or of X, too close only to both; else X alone.
            if (!alive_unit(target) || !range_ok(o, s, target, s.cls == C::TacticalBribe)) return false;
            if (s.cls == C::TacticalBribe) {
                // 0x5b07c0 (TACTICAL_COMBAT §5.4.1): range (above), the accept, then the credits: too few (or cost <= 0)
                // -> the "cannot" event and return 1 without converting (the order is used up, S78M_T06 Q7); else
                // break both stealth states, pay, convert.
                if (!bribe_accepts(o, target)) return false;
                const float cost = bribe_cost(o, target);  // -1: no cost data [port], free
                if (cost >= 0.0f && (!(cost > 0.0f) || (host_.pay_credits && !host_.pay_credits(o.owner, cost)))) {
                    event(AbilityEventKind::BribeRefused, sp.trigger, o.id, target, frame);
                    return true;
                }
                event(AbilityEventKind::BribeApplied, sp.trigger, o.id, target, frame);  // SFXEvent_Success
                visual(AbilityVisualKind::Bribed, frame, o.id, target, sp.desc);  // #1294 the bribe effects (presentation)
                // 0x3a9880 on U and X [port: break_stealth only when stealthed, so no StealthBroken event otherwise]
                if (o.stealthed) break_stealth(o, frame);
                if (Obj* x = obj(target))
                    if (x->stealthed) break_stealth(*x, frame);
                // cu8l t02 (CU8K_T02_T06_RE §2 rows 0x5b0962 / 0x5b096a): the stop-and-holds of the user, then the target
                // (one draw each when not a squad member).
                stop_order(o.id, frame, kStopHold);
                stop_order(target, frame, kStopHold);
            }
            sp.applied = 1;
            sp.target = target;
            // Hack: animation 0x5a (HACKING); Repair plays 0x5b (REPAIRING, apply 0x70c580: random variant, blend
            // 0.1) and its update 0x70cb90 repairs when 0x5b has finished. Its end on sim frames, else kHackFrames (§4.13).
            // [port] retail refuses the apply when the model lacks the clip (0x397ae0 == 0); the port cannot tell a model
            // without the clip from a host without clip data and keeps the fallback. Variant 0's length [port].
            // the clip plays on the user (0xFFFF: one synced draw when >= 2 variants; blend 0.1, [port] Hack's
            // blend taken as Repair's) and the timing reads the drawn variant.
            uint32_t len = 0;
            if (s.cls != C::TacticalBribe) {
                // mcx4 (MCX4_T10_RE_ANSWERS §15, Hack / Repair slots 10 / 11 0x701ab0 / 0x701ad0): with
                // Team_Member_With_Ability the first member of that type in the user's team acts (the clip and its timing
                // are its own); a user outside a team, or a team without such a member, acts itself.
                const ObjectId actor = acting_member(o, s);
                const int32_t at = s.cls == C::Repair ? kAnimRepairing : kAnimHacking;
                const uint32_t v = variant_count(actor, at) > 0 ? resolve_variant(actor, at, kDrawVariant) : 0u;
                const ClipTiming ct = clip_timing(actor, at, {}, v);
                len = ct.count > 0.0f ? static_cast<uint32_t>(frames_ceil(ct.end / ct.rate)) : static_cast<uint32_t>(kHackFrames);
                if (ct.count > 0.0f) queue_play(actor, at, v, false, 0.1f, 1.0f, frame);
            }
            sp.next = frame + len;
            start_recharge(o, s.cls == C::Hack ? kTargetedHack : (s.cls == C::Repair ? kTargetedRepair : kTacticalBribe));
            if (s.cls != C::TacticalBribe) stop_order(o.id, frame);  // the bribe's user is already held (above)
            event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
            // vis1 t06 (ABILITY_PARTICLES §2.4): Hack / Repair run the presentation on the target once per apply.
            if (s.cls != C::TacticalBribe && !s.look.target_particle_effect.empty())
                visual(AbilityVisualKind::TargetParticle, frame, o.id, target, sp.desc);
            if (s.cls == C::TacticalBribe) class_update(o, sp, frame);  // changes the owner at once
            return true;
        }

        case C::VehicleThief: {  // in [min, max] (2-D - radius) and one synced draw < chance
            if (!alive_unit(target)) return false;
            const float r = combat_->data().units[combat_->desc_index(target)].radius;
            const float d = combat::distance_xy(me, combat_->position(target)) - r;
            if (d < s.min_range || d > s.max_range) return false;
            if (!chance_roll_lt(s.activation_chance)) return false;
            // the victim's capture variant (+0xda8; the host resolves it), at the victim with its owner (one id).
            // s78n t12 (HERO_CLASH §8.4.3): the victim is not killed here - the host spawns the variant, kills the
            // victim only when that spawn succeeded (without a death clone) and boards the thief; a victim type
            // without a variant is boarded itself. CAPTURE_VEHICLE on in every case.
            SpawnRequest q;
            q.purpose = SpawnPurpose::CaptureVariant;
            q.position = combat_->position(target);
            q.facing = combat_->facing(target);
            q.owner = combat_->owner(target);
            q.source = o.id;
            q.target = target;
            q.ability_type = kCaptureVehicle;
            request_spawn(q);
            if (has(o, kCaptureVehicle)) set_active(o, kCaptureVehicle, true, frame, kNoObject);
            event(AbilityEventKind::EffectOn, kCaptureVehicle, o.id, target, frame);
            return true;
        }

        case C::MaximumFirepower: {  // 45-driven pulses until int(FPS x 45's Expiration_Seconds) or the target is lost [M]
            if (!alive_unit(target)) return false;
            sp.applied = 1;
            sp.target = target;
            o.active[kMaximumFirepower] = 1;
            start_active(o, kMaximumFirepower);
            sync_combat(o);
            if (o.combat_unit) combat_->order_attack(o.id, target);
            event(AbilityEventKind::EffectOn, kMaximumFirepower, o.id, target, frame);
            return true;
        }

        case C::CorruptSystems: {  // attaches CORRUPT_SYSTEMS (0x58) to the victim; recharge 0x4a
            if (!alive_unit(target) || !range_ok(o, s, target)) return false;
            Obj* v = obj(target);
            if (!v) return false;
            // stop-and-hold 0x3a9880 (0x71d40f, CU8K_T02_T06_RE §2) when the target is not corrupted yet
            if (!v->corrupted) stop_order(o.id, frame, kStopHold);
            v->corrupted = 1;
            sp.applied = 1;
            sp.target = target;
            sp.counter = frames_of(s.duration_secs, fps);
            start_recharge(o, kCorruptSystems);
            event(AbilityEventKind::EffectOn, kCorruptSystems, o.id, target, frame);
            return true;
        }

        case C::FlameThrower: {  // cone Damage_Arc, Damage_Amount over Fire_Time after Damage_Delay; recharge 16
            if (!alive_unit(target) || !range_ok(o, s, target)) return false;
            sp.applied = 1;
            sp.target = target;
            sp.next = frame + static_cast<uint32_t>(std::max(0, frames_of(s.fire_delay > 0.0f ? s.fire_delay : 0.0f, fps)));
            sp.counter = std::max(1, frames_of(s.duration_secs, fps));
            start_recharge(o, kFlameThrower);
            event(AbilityEventKind::EffectOn, kFlameThrower, o.id, target, frame);
            return true;
        }

        case C::ShieldFlare: {  // after Charge_Up_Seconds a shield-scaled blast capped by Max_Damage_Per_Victim
            sp.applied = 1;
            sp.next = frame + static_cast<uint32_t>(std::max(0, frames_of(s.charging_time, fps)));
            start_recharge(o, kShieldFlare);
            event(AbilityEventKind::EffectOn, kShieldFlare, o.id, kNoObject, frame);
            return true;
        }

        case C::Cable: {  // recharge and the cable circling start
            if (!alive_unit(target) || !range_ok(o, s, target)) return false;
            start_recharge(o, kCableAttack);
            if (host_.cable_attack) host_.cable_attack(o.id, target, s.min_range, s.max_range);  // §6.5
            // the cable phases run in the update (state 3: drop + pull)
            if (sp.applied) class_remove(o, sp, frame);  // a cable still on another walker lets it go first
            sp.applied = 1;
            sp.target = target;
            sp.phase = kCablePulling;
            sp.counter = 0;
            event(AbilityEventKind::Unhandled, sp.trigger, o.id, target, frame);
            return true;
        }

        case C::CancelSpecial: {
            // cu8f t01 (legacy docs/re/CU8F_T01_T02_T07_RE.md §1.2): CancelSpecialAbilityClass apply 0x6f3fc0 - its own accepts-target
            // first (refused: nothing), then SAP_Disable_All on the TARGET's manager, Begin_Effect (the target joins the
            // user's register: sp.victims) and the activation presentation (EffectOn).
            // (Objects are never added or erased inside this call chain, so `o` / `sp` stay valid.)
            if (!class_accepts(o, s, target, frame)) return false;
            set_abilities_disabled(target, true, frame);
            if (std::find(sp.victims.begin(), sp.victims.end(), target) == sp.victims.end()) sp.victims.push_back(target);
            sp.applied = 1;
            sp.target = target;
            event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
            return true;
        }

        default: return false;
    }
}

}  // namespace alamo::tactical::abilities
