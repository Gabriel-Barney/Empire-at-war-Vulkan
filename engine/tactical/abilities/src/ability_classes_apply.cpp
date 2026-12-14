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
    (void)hp;
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    const uint32_t fps = cfg_.fps;
    const Vec3 me = position(o);
    auto chance_roll_le = [&](float chance) {  // proceed when draw <= chance (Arc / Generic / Eat)
        if (!(chance > 0.0f)) return false;   // a chance of 0 refuses without drawing
        return draw_unit() <= chance;
    };
    auto chance_roll_lt = [&](float chance) { return draw_unit() < chance; };  // Earthquake / Telekinesis / Thief / Whirlwind
    switch (s.cls) {
        case C::EnhanceDefense:  // s78n t04 (§5.4.4 item 3c): per-player entries, not a unit aura
            enhance_defense_apply(o, sp, frame);
            return true;
        case C::CombatBonus:
        case C::BattlefieldModifier:
        case C::BasePower:
        case C::Weatherproof:
        case C::RetreatPrevention:
        case C::EnableAbility:
        case C::GarrisonUpgrade:  // tru3 t05
            aura_on(o, sp, frame);
            return true;

        case C::ForceHealing:  // 2.3.1: apply is a no-op; the update does the work
        case C::FindWeakness:  // #1343: likewise (update 0x6fb360 marks the target)
            sp.applied = 1;
            return true;

        case C::StarbaseUpgrade:  // legacy docs/re/STATION_HANGARS_SOUND.md §1.1: armed at creation; the swap runs on the first service
            sp.applied = 1;
            sp.phase = 0;
            return true;

        case C::Berserker: {  // 2.3.2; the speed override (locomotor +0x2a0) is read through speed_override() while applied
            if (!alive_unit(target) || !range_ok(o, s, target)) return false;
            sp.applied = 1;
            sp.target = target;
            sp.counter = frames_of(s.berserker_duration, fps);
            start_recharge(o, kBerserker);
            // r3h t03 (§4.15, apply 0x712dc0): SpinMove (0x68) loops from here, 0xFFFF (one synced draw), blend 0.5, speed 1.
            play_anim(o, kAnimBerserk, {}, kDrawVariant, true, 1.0f, kAnimStay, frame, 0.5f);
            event(AbilityEventKind::EffectOn, kBerserker, o.id, target, frame);
            return true;
        }

        case C::ProximityMines: {  // 2.3.3 apply 0x71a4d0 + spawn 0x71a650
            if (target != kNoObject && combat_->has_unit(target) && !range_ok(o, s, target)) return false;
            const Vec3 at = (target != kNoObject && combat_->has_unit(target)) ? combat_->position(target) : me;
            stop_order(o.id, frame, kStopHold);  // stop-and-hold 0x3a9880 (0x71a517, CU8K_T02_T06_RE §2)
            start_recharge(o, kProximityMines);
            for (ObjectId m : o.members)
                if (Obj* mo = obj(m)) start_recharge(*mo, kProximityMines);
            const UnitAbilityRecord* r67 = record_of(o, kProximityMines);
            const float R = r67 ? r67->area_effect_decal_distance : 0.0f;
            for (int32_t i = 0; i < s.spawn_count; ++i) {
                const float ang = draw_float(0.0f, 360.0f) * kDegToRad;  // angle Get_Float(0, 360) degrees
                const float rad = draw_float(-R, R);                      // radius Get_Float(-R, R)
                float sn = 0.0f, cs = 1.0f;
                dmath::sincos(ang, sn, cs);
                Vec3 p{at.x + cs * rad, at.y + sn * rad, at.z};
                if (host_.ground_height) p.z = host_.ground_height(p.x, p.y);
                if (s.spawn_type < 0) continue;  // [port] unknown Mine_Type: draws consumed, nothing created
                SpawnRequest q;
                q.purpose = SpawnPurpose::Mine;
                q.object_type = s.spawn_type;
                q.position = p;
                q.facing = combat_->has_unit(o.id) ? combat_->facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
                q.owner = o.owner;
                q.source = o.id;
                q.ability_type = kProximityMines;
                Mine mine;
                mine.serial = request_spawn(q);
                mine.owner = o.owner;
                mine.pos = p;
                mine.trigger = s.trigger_radius;
                mine.arm = frame + static_cast<uint32_t>(frames_of(s.activation_time, fps)) + 1u;
                mines_.push_back(mine);
            }
            event(AbilityEventKind::EffectOn, kProximityMines, o.id, target, frame);
            return true;
        }

        case C::Earthquake:
        case C::Telekinesis: {  // 2.3.4
            if (!alive_unit(target)) return false;
            if (sp.applied) class_remove(o, sp, frame);  // remove the previous effect (plays the release clip)
            // §4.14: Earthquake refuses while the owner shows FB_Release (any phase; also the one the removal just
            // started); Telekinesis has no animation gate.
            if (s.cls == C::Earthquake && anim_before(o, frame).type == kAnimFbRelease) return false;
            // Telekinesis 0x6fe1b0 refuses a target its TELEKINESIS_TARGET behaviour already holds (0x63efa0)
            if (s.cls == C::Telekinesis && target_affected(target, C::Telekinesis, o.id)) return false;
            if (moving(o) || !range_ok(o, s, target)) return false;
            if (!chance_roll_lt(s.activation_chance)) return false;  // one synced draw < Activation_Chance
            if (s.cls == C::Earthquake) {  // also ends the owner's own Force_Cloak (stealth breaks, 0.3 s)
                if (o.stealthed) break_stealth(o, frame);
            }
            stop_order(o.id, frame);
            sp.applied = 1;
            sp.target = target;
            sp.value = max_health_and_shield(target) * s.damage_percentage + s.damage_amount;  // D
            // trl2 t03 (TACTICAL_GAPS §2.3.4): the target behaviour starts in state 1 (ramp in) at this frame; no damage
            // timer yet (`radius` holds the next damage time in seconds once state 2 starts, 0 = none).
            sp.phase = 1;
            sp.counter = static_cast<int32_t>(frame);
            sp.radius = 0.0f;
            if (s.cls == C::Telekinesis) start_recharge(o, kForceTelekinesis);
            // §4.14: FB_Attack / FTK_Attack one-shot, then the hold clip loops
            play_anim(o, s.cls == C::Earthquake ? kAnimFbAttack : kAnimFtkAttack, {}, kDrawVariant, false, 1.0f, kAnimHoldLoop, frame,
                      0.2f);
            event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
            return true;
        }

        case C::GrenadeAttack: {  // 2.3.5
            if (!alive_unit(target)) return false;
            if (s.requires_direct_command && !direct_ctx_ && combat_->ai_player(o.owner)) return false;
            if (!range_ok(o, s, target) || s.projectile < 0) return false;
            // S8 t04 (LOB_SOLVER §3.4): Grenade_Type is a category-3 projectile with a lob solution from the unit's
            // position to the target's position (no z adjust); otherwise refused (the ability is not consumed).
            if (!combat_->lob_solution(static_cast<uint32_t>(s.projectile), me, combat_->position(target))) return false;
            // S8 t10 follow-up (LOB_SOLVER §3.5 "Facing at apply", last item): with ABILITY_COUNTDOWN and unit ability 22's
            // counter > 0 the apply returns 1 WITHOUT the face / stop / lock / pending block: the request is consumed (a
            // pending order is not retried) and nothing is thrown [M on the meaning; the port applies the flow as read].
            if (desc(o).countdown && o.cd.counter[kStickyBomb] > 0) return true;
            snap_face(o, target);  // yaw snapped to the target's raw position
            stop_order(o.id, frame, kStopHold);  // stop-and-hold 0x3a9880 (0x7009de, CU8K_T02_T06_RE §2)
            lock_pair(o, kLockGrenade, true, frame);  // stop, lock (0x3a8e50 1; A1_READINGS §28.9)
            sp.applied = 1;
            sp.target = target;
            sp.phase = 0;
            sp.next = frame;  // toss starts once not moving / turning
            // Disable TARGETING (slot 9) only - the targets are kept (was clear_targets).
            if (o.combat_unit) combat_->set_flag(o.id, combat::kUnitTargetingSuspended, true);
            return true;
        }

        case C::ForceLightning: {  // 2.3.6 apply 0x6fd010
            if (!alive_unit(target) || moving(o)) return false;
            if (anim_before(o, frame).type == kAnimFlAttack) return false;  // §4.14: refused while FL_Attack runs
            ObjectId primary = target;
            if (const Obj* to = obj(target); to && to->container != kNoObject && !alive_unit(primary)) primary = to->container;
            if (!range_ok(o, s, primary)) return false;
            stop_order(o.id, frame);
            lightning_targets(o, s, primary, sp.victims);
            for (ObjectId v : sp.victims) {  // each target takes its current health (kill-all, damage multipliers only)
                if (!alive_unit(v)) continue;
                DamageRequest r;
                r.victim = v;
                r.amount = combat_->health(v);
                r.kind = kKind4;
                r.source = o.id;
                combat_->take_damage(r, frame);
            }
            start_recharge(o, kForceLightning);
            play_anim(o, kAnimFlAttack, {}, kDrawVariant, false, 1.0f, kAnimIdle, frame, 0.1f);  // §4.14: the cast lasts the clip
            event(AbilityEventKind::EffectOn, kForceLightning, o.id, primary, frame);
            // vis1 t06 (ABILITY_PARTICLES §2.3): the target particle on the first entry of the victim list.
            if (!s.target_particle_effect.empty())
                visual(AbilityVisualKind::TargetParticle, frame, o.id, sp.victims.empty() ? primary : sp.victims.front(), sp.desc);
            return true;  // update is visuals only
        }

        case C::ForceWhirlwind:
        case C::StunWave:
        case C::ForceConfuse: {  // 2.3.7
            const bool direct = direct_ctx_ != 0 || target == kNoObject || target == o.id;
            const float range = s.cls == C::ForceWhirlwind ? s.damage_range : s.wave_range;
            if (sp.applied) return true;  // "true at once when a wave runs"
            if (!direct) {  // auto-use pre-check: distance band, >= 1 eligible victim in range, Whirlwind chance roll
                if (alive_unit(target)) {
                    const float d2 = combat::distance2_xy(me, combat_->position(target));
                    if (d2 < s.min_range * s.min_range || d2 > s.max_range * s.max_range) return false;
                }
                sp.victims.clear();
                const uint32_t n = wave_victims(o, sp, range, scratch_);
                if (n == 0) return false;
                if (s.cls == C::ForceWhirlwind) {
                    const float chance = s.chance_curve.empty() ? s.activation_chance : s.chance_curve.eval(static_cast<float>(n));
                    if (!chance_roll_lt(chance)) return false;  // [M: curve argument = the victim count]
                }
            }
            sp.applied = 1;
            sp.victims.clear();
            sp.target = target;
            const int32_t interval = std::max(1, interval_of(s));
            sp.value = (s.travel_time > 0.0f) ? (static_cast<float>(interval) / static_cast<float>(fps)) / s.travel_time * range : range;
            sp.radius = sp.value;
            start_recharge(o, s.cls == C::ForceWhirlwind ? kForceWhirlwind : (s.cls == C::StunWave ? kStun : kForceConfuse));
            event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
            class_update(o, sp, frame);  // the first ring
            return true;
        }

        case C::ArcSweep:
        case C::GenericAttack:
        case C::EatAttack: {  // 2.3.8
            if (!alive_unit(target) || moving(o)) return false;
            {  // §4.14 gates (owner's primary slot as of the last advance)
                const AnimView v = anim_before(o, frame);
                if (s.cls == C::GenericAttack) {  // its own Attack_Animation in any phase, then busy
                    if ((v.type >= 0 && v.type == anim_type_of(s.attack_anim)) || anim_busy(o, frame)) return false;
                } else {  // Arc / Eat: the per-owner class state, the literal Attack (5) unless finished; Eat also busy
                    if (class_state(o, s.cls) || (v.type == kAnimAttack && !v.finished)) return false;
                    if (s.cls == C::EatAttack && anim_busy(o, frame)) return false;
                }
            }
            if (!range_ok(o, s, target)) return false;
            if (s.cls != C::EatAttack && o.combat_unit) {
                const float lim = s.cls == C::ArcSweep ? 15.0f : 5.0f;
                if (!facing_within(combat_->facing(o.id), me, combat_->position(target), lim)) return false;
            }
            if (!chance_roll_le(s.activation_chance)) return false;
            stop_order(o.id, frame);
            sp.applied = 1;
            sp.target = target;
            sp.next = frame;  // animation start
            sp.phase = 0;
            sp.radius = s.right_to_left ? 0.5f * s.arc_width : -0.5f * s.arc_width;  // sweep start angle
            sp.victims.clear();
            // §4.14: Attack_Animation one-shot at Speedup, blend 0.2, then the default idle (Arc: the explicit Subindex
            // variant; Generic / Eat: 0xFFFF; [port] Eat plays at the apply)
            // r3h review: sp.cooldown = the variant played, whose clip times the attack (class_update)
            sp.cooldown = static_cast<int32_t>(
                play_anim(o, -1, s.attack_anim, s.cls == C::ArcSweep ? static_cast<uint32_t>(std::max(0, s.anim_sub_index)) : kDrawVariant,
                          false, s.anim_speedup, kAnimIdle, frame, 0.2f));
            event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
            return true;
        }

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

        case C::DrainLife: {  // 2.3.10
            if (!alive_unit(target) || !range_ok(o, s, target)) return false;
            if (s.charging_time > 0.0f && combat::distance_xy(me, combat_->position(target)) > s.targets_radius) return false;
            lightning_targets(o, s, target, sp.victims);
            stop_order(o.id, frame, kStopHold);  // stop-and-hold 0x3a9880 (0x71ae72, CU8K_T02_T06_RE §2)
            sp.applied = 1;
            sp.target = target;
            sp.counter = frames_of(s.duration_secs, fps);
            start_recharge(o, kDrainLife);
            event(AbilityEventKind::EffectOn, kDrainLife, o.id, target, frame);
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
            if (s.cls != C::TacticalBribe && !s.target_particle_effect.empty())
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

        case C::Spawn: {
            // mcx4 t06 (Spawn_Ability apply 0x71db50 [H], MCX4_RE_ANSWERS_TACTICAL §14). State in the SpecialState [port]:
            // phase 0 idle / 1 creation countdown (`next` = the creation frame) / 2 bomber requested / 3 bomber bound /
            // 4 bomber ordered (`next` = that frame); `cooldown` = the frame the recharge ends; `frames` = the last
            // release frame (+0x3b4); `victims` = {the tracked bomber}.
            if (!alive_unit(target) || !enemy(o.owner, combat_->owner(target)) || !range_ok(o, s, target)) return false;
            if (s.spawn_type < 0) return false;  // [port] no Object_Type: nothing could be created
            if (sp.phase != 0 || !sp.victims.empty()) return false;         // a bomber is pending or tracked
            if (static_cast<int64_t>(frame) < sp.cooldown) return false;    // the recharge countdown is > 0
            if (sp.frames > 0 && frame < static_cast<uint32_t>(sp.frames) + fps) return false;  // < 1 s since the last release
            // 1. hold the user ([port] the stop-and-hold), Attack (5) blend 0.1 speed 1, the yaw snapped to the target
            stop_order(o.id, frame, kStopHold);
            queue_play(o.id, kAnimAttack, kDrawVariant, false, 0.1f, 1.0f, frame);
            snap_face(o, target);
            // 2. creation countdown max(1, int(FPS x delay)); recharge int(FPS x Recharge_Time_In_Seconds) from now.
            // [port] the creation runs on frame + countdown (retail counts it down in the per-frame update).
            sp.next = frame + static_cast<uint32_t>(std::max(1, frames_of(s.creation_delay, fps)));
            sp.cooldown = static_cast<int32_t>(frame) + std::max(0, frames_of(s.recharge_time_in_seconds, fps));
            // 3. [port] the Target_Particle_Effect at the bone is presentation: not created.
            sp.applied = 1;
            sp.phase = 1;
            sp.target = target;
            event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
            return true;
        }

        case C::BuzzDroids: {
            // mcx4 (MCX4_T10_RE_ANSWERS §15, apply 0x71c430): the cloud (Object_Type) is created at once at the target's
            // position; its pack: active from now + int(FPS x Activation_Time_In_Seconds), Chase_Radius, Damage_Radius,
            // Own_ / Enemy_Damage_Per_Second and the target position (buzz_update runs it).
            if (target != kNoObject && combat_->has_unit(target) && !range_ok(o, s, target)) return false;
            stop_order(o.id, frame, kStopHold);  // cu8l t02 (CU8K_T02_T06_RE §2 row 0x71c4b2)
            const Vec3 at = (target != kNoObject && combat_->has_unit(target)) ? combat_->position(target) : me;
            if (s.spawn_type >= 0) {
                SpawnRequest q;
                q.purpose = SpawnPurpose::Summon;
                q.object_type = s.spawn_type;
                q.position = at;
                q.facing = o.combat_unit ? combat_->facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
                q.owner = o.owner;
                q.source = o.id;
                q.ability_type = kBuzzDroids;
                BuzzCloud c;
                c.serial = request_spawn(q);
                c.made = frame;
                c.end = frame + static_cast<uint32_t>(std::max(0, frames_of(s.activation_time, fps)));
                c.chase = s.chase_radius;
                c.radius = s.damage_range;
                c.own = s.own_damage_per_second;
                c.enemy = s.enemy_damage_per_second;
                c.point = at;
                buzz_.push_back(c);
            }
            start_recharge(o, kBuzzDroids);
            event(AbilityEventKind::EffectOn, kBuzzDroids, o.id, target, frame);
            return true;
        }

        case C::Summon:
        case C::Radioactive: {  // create Object_Type (one id) after Creation_Delay / Spray_Time
            if (target != kNoObject && combat_->has_unit(target) && !range_ok(o, s, target)) return false;
            // cu8l t02 (CU8K_T02_T06_RE §2 rows 0x71c4b2 / 0x71ce72 / 0x712727): Buzz_Droids, Summon and Radioactive_
            // Contaminate stop and hold the user (one draw when not a squad member). [port] Radioactive's hold is at the
            // apply (retail: when the throw starts, anim 0x70).
            stop_order(o.id, frame, kStopHold);
            // r3h t01 (CU8K_T02_T06_RE §2 row 0x712727): Radioactive_Contaminate's throw plays Contaminate_Attack (0x70) on
            // the user. [port] at the apply, 0xFFFF, blend 0, one-shot; the IDLE behaviour follows.
            if (s.cls == C::Radioactive) queue_play(o.id, kAnimContaminate, kDrawVariant, false, 0.0f, 1.0f, frame);
            sp.applied = 1;
            sp.point = (target != kNoObject && combat_->has_unit(target)) ? combat_->position(target) : me;
            sp.next = frame + static_cast<uint32_t>(std::max(0, frames_of(s.creation_delay, fps)));
            const uint8_t t = s.cls == C::Radioactive ? kRadioactiveContaminate : kSummon;
            start_recharge(o, t);
            event(AbilityEventKind::EffectOn, t, o.id, target, frame);
            return true;
        }

        case C::ClusterBomb: {  // 12 x Bomb_Type armed with Detonation_Time_In_Secs; recharge 0x3d
            if (s.projectile < 0) return false;
            const int32_t n = s.spawn_count > 0 ? s.spawn_count : 12;
            for (int32_t i = 0; i < n; ++i) {  // [port] scatter of the bombs not traced: all at the user
                combat::ProjectileLaunch l;
                l.shooter = o.combat_unit ? o.id : kNoObject;
                l.owner = o.owner;
                l.projectile = static_cast<uint32_t>(s.projectile);
                l.from = me;
                l.point = me;
                l.fuse_seconds = s.fuse_time;
                combat_->launch_projectile(l, frame);
            }
            start_recharge(o, kClusterBomb);
            event(AbilityEventKind::EffectOn, kClusterBomb, o.id, kNoObject, frame);
            return true;
        }

        case C::RemoteBomb: {  // apply 0x719c90 (LOB_SOLVER §3.5); DETONATE_REMOTE_BOMB (65) sets the bombs off (0x280ec0)
            if (s.projectile < 0) return false;
            if (sp.applied) return false;  // [port] a toss is running (retail would overwrite the pending pack)
            const bool has_target = target != kNoObject && combat_->has_unit(target);
            // Range tests 0x48d820 / 0x48e100 against the target's garrison host when it is garrisoned (0x39b1a0); the solve
            // uses the target itself: Bomb_Type needs a lob solution from the unit's position to the target's position +
            // Ranged_Target_Z_Adjust (0x398440).
            if (has_target && !range_ok(o, s, remote_bomb_range_target(target))) return false;
            if (has_target && !combat_->lob_solution(static_cast<uint32_t>(s.projectile), me, combat_->target_point(target)))
                return false;
            // face (the yaw snapped to the target's raw position, LOB_SOLVER §3.5 "Facing at apply"), stop,
            // movement lock, TARGETING disabled [port: its targets cleared, as Grenade_Attack]; pending "waiting to stop" with
            // the target. No toss and no recharge yet (class_update). [port] Without a target object the bomb is placed at the
            // unit at the toss.
            if (has_target) snap_face(o, target);
            stop_order(o.id, frame, kStopHold);  // stop-and-hold 0x3a9880 (0x719db2, CU8K_T02_T06_RE §2)
            lock_pair(o, kLockRemoteBomb, true, frame);
            if (o.combat_unit) combat_->set_flag(o.id, combat::kUnitTargetingSuspended, true);  // TARGETING disabled
            sp.applied = 1;
            sp.target = has_target ? target : kNoObject;
            sp.phase = 0;
            sp.next = frame;
            sp.counter = 0;
            event(AbilityEventKind::EffectOn, kPlaceRemoteBomb, o.id, target, frame);  // the presentation (0x48e4d0)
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

        case C::Infection: {  // throws Infection_Projectile (Causes_Infection: combat attaches INFECTION on the hit)
            if (!alive_unit(target) || !range_ok(o, s, target) || s.projectile < 0) return false;
            // cu8l t02 (CU8K_T02_T06_RE §2 row 0x6cc6eb): stop-and-hold the user (IG-88: one draw). [port] its movement
            // lock is not modelled (no release traced); after the hold it would draw nothing.
            stop_order(o.id, frame, kStopHold);
            combat::ProjectileLaunch l;
            l.shooter = o.combat_unit ? o.id : kNoObject;
            l.owner = o.owner;
            l.projectile = static_cast<uint32_t>(s.projectile);
            l.from = me;
            l.target = target;
            combat_->launch_projectile(l, frame);
            start_recharge(o, kInfection);
            event(AbilityEventKind::EffectOn, kInfection, o.id, target, frame);
            return true;
        }

        case C::SaberThrow:
        case C::Cable: {  // recharge (+ the cable circling start)
            if (!alive_unit(target) || !range_ok(o, s, target)) return false;
            start_recharge(o, s.cls == C::SaberThrow ? kSaberThrow : kCableAttack);
            if (s.cls == C::Cable && host_.cable_attack) host_.cable_attack(o.id, target, s.min_range, s.max_range);  // §6.5
            if (s.cls == C::Cable) {  // the cable phases run in the update (state 3: drop + pull)
                if (sp.applied) class_remove(o, sp, frame);  // a cable still on another walker lets it go first
                sp.applied = 1;
                sp.target = target;
                sp.phase = kCablePulling;
                sp.counter = 0;
            }
            event(AbilityEventKind::Unhandled, sp.trigger, o.id, target, frame);
            // cu8k t01 (CU8F_T01_T02_T07_RE §2.7 item 1): a saber throw records the target point at the apply (0x398440:
            // position + Ranged_Target_Z_Adjust) in the event's point and value 1; the host throws the Saber_Name
            // projectile kSaberThrowDelay frames later (SWORD_THROW past its half) and runs the thrower's
            // SWORD_CONTROL / SWORD_CATCH machine from the projectile (TacticalBattle saber service).
            if (s.cls == C::SaberThrow) {
                events_.back().point = combat_->target_point(target);
                events_.back().value = 1;
            }
            return true;
        }

        case C::WeaponSwap:  // Permanent_Weapon_Swap (TACTICAL_GAPS 2.3): obj +0x324 := Weapon_Index [port: team -> members]
            sp.applied = 1;
            if (o.combat_unit) {
                combat_->set_weapon_index(o.id, s.weapon_index);
            } else {
                for (ObjectId m : o.members)
                    if (combat_->has_unit(m)) combat_->set_weapon_index(m, s.weapon_index);
            }
            event(AbilityEventKind::EffectOn, sp.trigger, o.id, kNoObject, frame);
            return true;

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
