#include "ability_classes_internal.hpp"

namespace alamo::tactical::abilities {

using combat::DamageRequest;
using combat::HardpointKind;
using combat::ModList;
using namespace class_detail;

namespace {

// Signed XY bearing (degrees, -180..180) of p relative to the unit's facing.
float bearing_deg(Vec3 f, Vec3 from, Vec3 p) {
    const float a = dmath::atan2(p.y - from.y, p.x - from.x) - dmath::atan2(f.y, f.x);
    float d = a / kDegToRad;
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    return d;
}

}  // namespace

// ================================================================================================
// update (vf4, at the class interval)
// ================================================================================================

void AbilitySystem::class_update(Obj& o, SpecialState& sp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    const uint32_t fps = cfg_.fps;
    const Vec3 me = position(o);
    switch (s.cls) {
        case C::ForceHealing: heal_pass(o, s, frame); return;
        case C::FindWeakness: find_weakness_pass(o, sp, s, frame); return;  // #1343

        case C::StarbaseUpgrade: {  // 0x70ec20: once (SAP +0x230), then Kill(upgrade object, flag 1) whatever happened
            if (sp.phase != 0) return;
            sp.phase = 1;
            // §1.2 step 1: the object itself when it is a station, else its parent container (+0x2b0) when that is one.
            auto is_station = [&](ObjectId id) {
                return id != kNoObject && alive_unit(id) && combat_->data().units[combat_->desc_index(id)].repairs_hardpoints;
            };
            ObjectId st = kNoObject;
            if (is_station(o.id)) {
                st = o.id;
            } else if (host_.upgrade_container) {
                st = host_.upgrade_container(o.id);
            } else if (is_station(o.container)) {
                st = o.container;
            } else {  // [port] no host query: the owner's lowest-id live station
                for (size_t i = 0; i < combat_->unit_count() && st == kNoObject; ++i) {
                    const ObjectId u = combat_->unit_id_at(i);
                    if (is_station(u) && combat_->owner(u) == o.owner) st = u;
                }
            }
            if (is_station(st)) {  // steps 2-11 are the host's (SpawnPurpose::StationUpgrade)
                SpawnRequest q;
                q.purpose = SpawnPurpose::StationUpgrade;
                q.position = combat_->position(st);
                q.facing = combat_->facing(st);
                q.owner = combat_->owner(st);
                q.source = st;
                q.target = o.id;
                request_spawn(q);
                sp.target = st;
            }
            event(AbilityEventKind::RemoveSilently, 0, o.id, kNoObject, frame);
            return;
        }

        case C::Berserker: {  // 2.3.2 update
            sp.counter = dec_wrap(sp.counter);
            if (sp.counter < 1) {
                remove_special(o, sp, frame);
                return;
            }
            // r3h t03 (§4.15, update 0x712fd0): the current clip is "near its end" when its frame >= count - 2 - speed (or it
            // has finished; 0x39a180). Near the end the update runs every frame, else only when counter % 5 == 0; a damage
            // pass needs the clip strictly inside 20 %-80 % of its frame count. Near the end SpinMove restarts (0xFFFF: a
            // new synced variant draw, loop, blend 0.1). The clip is the record's SpinMove (the drawn variant: frame count
            // = end + 2, loops wrap at count - 1); no clip data: always open, never near the end (§4.13 fallback).
            bool window = true, near_end = false;
            if (o.anim_type == kAnimBerserk && o.anim_loop) {
                const float count = o.anim_end + 2.0f;
                const float n = frame > o.anim_start ? static_cast<float>(frame - o.anim_start) : 0.0f;
                const float pos = std::fmod(n * o.anim_rate, count - 1.0f);
                near_end = pos >= count - 2.0f - 1.0f;
                window = pos > 0.2f * count && pos < 0.8f * count;
            }
            if ((near_end || sp.counter % 5 == 0) && window) {
                for (size_t i = 0; i < combat_->unit_count(); ++i) {
                    const ObjectId u = combat_->unit_id_at(i);
                    if (!alive_unit(u) || !enemy(o.owner, combat_->owner(u))) continue;
                    const combat::UnitDesc& ud = combat_->data().units[combat_->desc_index(u)];
                    if (!ud.has_locomotor || (combat_->flags(u) & combat::kUnitSkipTargeting)) continue;
                    if (combat::distance3(me, combat_->position(u)) - ud.radius > s.berserker_damage_range) continue;
                    DamageRequest r;
                    r.victim = u;
                    r.amount = s.berserker_damage;
                    r.kind = kKind16;
                    r.source = o.id;
                    combat_->take_damage(r, frame);
                    if (o.dead) return;
                }
            }
            if (near_end) play_anim(o, kAnimBerserk, {}, kDrawVariant, true, 1.0f, kAnimStay, frame, 0.1f);  // after the pass
            // target upkeep: drop it when not moving and beyond Damage_Range; pick the nearest acceptable enemy with
            // (squared distance - radius) < (1.3 x Activation_Max_Range)^2 (mixed units - the quirk is kept) and move to it.
            bool keep = alive_unit(sp.target);
            if (keep && !moving(o) && combat::distance3(me, combat_->position(sp.target)) > s.berserker_damage_range) keep = false;
            if (!keep) {
                ObjectId best = kNoObject;
                float best_d = 0.0f;
                const float lim = 1.3f * s.max_range;
                for (size_t i = 0; i < combat_->unit_count(); ++i) {
                    const ObjectId u = combat_->unit_id_at(i);
                    if (!class_accepts(o, s, u, frame)) continue;
                    const float d2 = combat::distance2_xy(me, combat_->position(u)) - combat_->data().units[combat_->desc_index(u)].radius;
                    if (!(d2 < lim * lim)) continue;
                    if (best == kNoObject || d2 < best_d) {
                        best = u;
                        best_d = d2;
                    }
                }
                if (best == kNoObject) {
                    remove_special(o, sp, frame);
                    return;
                }
                sp.target = best;
                move_order(o.id, combat_->position(best), frame);
            }
            return;
        }

        case C::Earthquake:
        case C::Telekinesis: {  // the target behaviour (0x633330 / 0x63fa30 service)
            if (!alive_unit(sp.target) || !range_ok(o, s, sp.target)) {
                remove_special(o, sp, frame);
                return;
            }
            // trl2 t03 (TACTICAL_GAPS §2.3.4): times are float seconds, frame / FPS. State 1 ramps over the GameConstants
            // transition time; at ramp >= 1 (also a non-number: retail's maxss / comiss take that branch) state 2 starts
            // with the next damage time := now when D > 0. State 2 deals Take_Damage(kind 3, D) once the next damage time
            // (non-zero) is <= now and adds Damage_Interval_In_Secs to it. [port] Serviced at this special's update.
            const float now = static_cast<float>(frame) / static_cast<float>(fps);
            if (sp.phase == 1) {
                const float start = static_cast<float>(static_cast<uint32_t>(sp.counter)) / static_cast<float>(fps);
                const float ramp_time =
                    s.cls == C::Earthquake ? cfg_.earthquake_transition_time : cfg_.telekinesis_transition_time;
                const float ramp = (now - start) / ramp_time;
                if (!(ramp < 1.0f)) {
                    sp.phase = 2;
                    if (sp.value > 0.0f) sp.radius = now;
                }
                return;
            }
            if (sp.radius <= now && sp.radius != 0.0f) {
                sp.radius = sp.radius + s.damage_interval;
                DamageRequest r;
                r.victim = sp.target;
                r.amount = sp.value;
                r.kind = kKind3;
                r.source = o.id;
                combat_->take_damage(r, frame);
            }
            return;
        }

        case C::GrenadeAttack: {  // 2.3.5 update: toss once not moving, throw at Spawn_Frame (one projectile)
            if (sp.phase == 0) {
                if (moving(o)) return;
                sp.phase = 1;
                sp.next = frame;  // toss animation start (-1 = at once)
            }
            const ClipTiming ct = clip_timing(o.id, -1, s.toss_anim);
            const float anim = static_cast<float>(frame - sp.next) * ct.rate;
            if (sp.phase == 1 && anim >= s.spawn_frame) {
                sp.phase = 2;  // thrown
                bool spawned = false;
                if (alive_unit(sp.target) && s.projectile >= 0) {
                    combat::ProjectileLaunch l;
                    l.shooter = o.combat_unit ? o.id : kNoObject;
                    l.owner = o.owner;
                    l.projectile = static_cast<uint32_t>(s.projectile);
                    // S8 t04 (TACTICAL_GAPS §2.3.5, LOB_SOLVER §5): thrown from the unit through the spawner (the
                    // grenade branch: solve, arc, nothing without an arc) with its BOMB armed with the timer. #728: from
                    // Grenade_Spawn_Bone on the unit's model (0x700a70 -> 0x12d2a0, as Remote_Bomb's Spawn_Bone); no such
                    // bone -> the unit's position + its Ranged_Target_Z_Adjust (0x398440).
                    l.from = o.combat_unit ? combat_->target_point(o.id) : position(o);
                    if (Vec3 bp; !s.spawn_bone.empty() && host_.bone_position && host_.bone_position(o.id, s.spawn_bone, bp) > 0)
                        l.from = bp;
                    l.target = sp.target;
                    l.point = combat_->position(sp.target);
                    l.fuse_seconds = s.fuse_time > 0.0f ? s.fuse_time : -1.0f;  // [port] no timer: impact only
                    l.toss = true;
                    spawned = combat_->launch_projectile(l, frame);
                }
                // S8 t06 (LOB_SOLVER §5.2): the throw 0x700a70 returns 0 on a null spawn - the ability is not set active
                // and no recharge starts; the animation still ends the ability as usual.
                if (spawned) {
                    o.active[kStickyBomb] = 1;
                    start_recharge(o, kStickyBomb);
                }
            }
            // animation end (no Toss_Anim clip: at the throw): targeting / locomotion resume, unlock
            if (sp.phase == 2 && (ct.count <= 0.0f || anim >= ct.end)) remove_special(o, sp, frame);
            return;
        }

        case C::RemoteBomb: {  // update 0x719ee0 (LOB_SOLVER §3.5); phase 0 waiting to stop, 1 Toss_Anim, 2 tossed
            if (sp.phase == 0) {  // 1. wait while the locomotor still moves, then start the toss
                if (moving(o)) return;
                sp.phase = 1;
                sp.next = frame;
                if (s.toss_anim.empty()) {  // Toss_Anim -1: toss at once; no animation runs, so the same service ends it
                    remote_bomb_toss(o, s, sp.target, frame);
                    sp.phase = 2;
                    remove_special(o, sp, frame);
                    return;
                }
                // Toss_Anim one-shot (0x3a92f0, speed 1). sp.counter = the play was recorded (clip data): later plays that
                // replace it are seen as an interruption.
                // [port] 0xFFFF, blend 0; sp.cooldown = the variant played (its clip times the toss and the end)
                sp.cooldown = static_cast<int32_t>(play_anim(o, -1, s.toss_anim, kDrawVariant, false, 1.0f, kAnimIdle, frame));
                const int32_t tt = anim_type_of(s.toss_anim);
                sp.counter = (tt >= 0 && o.anim_type == tt && o.anim_start == frame) ? 1 : 0;
            }
            // 3. the animation was replaced: the same cleanup, no toss.
            if (sp.counter != 0 && (o.anim_type != anim_type_of(s.toss_anim) || o.anim_start != sp.next)) {
                remove_special(o, sp, frame);
                return;
            }
            // 2. animation frame >= Spawn_Frame (n x rate, §4.13; [port] no clip: rate 1): toss once (0x71a200, the
            // recharge only when a bomb spawned); at its end (no clip: at the toss) unlock and end the ability.
            const ClipTiming ct = clip_timing(o.id, -1, s.toss_anim, static_cast<uint32_t>(std::max(0, sp.cooldown)));
            const float anim = static_cast<float>(frame - sp.next) * ct.rate;
            if (sp.phase == 1 && anim >= s.spawn_frame) {
                sp.phase = 2;
                remote_bomb_toss(o, s, sp.target, frame);
            }
            if (ct.count > 0.0f ? anim >= ct.end : sp.phase == 2) remove_special(o, sp, frame);
            return;
        }

        case C::ForceWhirlwind:
        case C::StunWave:
        case C::ForceConfuse: {  // the wave grows by its step per update up to the range
            const float range = s.cls == C::ForceWhirlwind ? s.damage_range : s.wave_range;
            wave_victims(o, sp, sp.radius, scratch_);
            for (ObjectId v : scratch_) {
                sp.victims.push_back(v);
                if (s.cls == C::ForceWhirlwind) {
                    DamageRequest r;
                    r.victim = v;
                    r.amount = s.damage_amount;
                    r.kind = kKind2;
                    r.source = o.id;
                    combat_->take_damage(r, frame);
                    // r3h t01 (TACTICAL_GAPS §2.3.7): the Whirlwind victim plays FW_Attack (0x1f). [port] 0xFFFF, blend 0,
                    // one-shot, only when it survived (a killed victim plays its death).
                    if (alive_unit(v)) queue_play(v, kAnimFwAttack, kDrawVariant, false, 0.0f, 1.0f, frame);
                } else if (s.cls == C::StunWave) {
                    // vis1 t06 (ABILITY_PARTICLES §4): each victim the apply stunned gets Stunned_Effect.
                    if (combat_->stun_unit(v, trunc_i32(s.wave_time * 30.0f), frame) && !s.stunned_effect.empty())  // literal 30.0
                        visual(AbilityVisualKind::StunnedEffect, frame, o.id, v, sp.desc);
                } else if (Obj* vo = obj(v)) {
                    confuse(*vo, s.wave_time, frame);  // 2 synced draws per victim
                }
                if (o.dead) return;
            }
            if (!(sp.radius < range)) {
                remove_special(o, sp, frame);
                return;
            }
            sp.radius = std::min(range, sp.radius + sp.value);
            return;
        }

        case C::ArcSweep:
        case C::GenericAttack:
        case C::EatAttack: {  // Attack_Animation on sim frames x rate x Attack_Animation_Speedup (§4.13)
            // r3h review: Arc its Subindex variant, Generic / Eat the variant the apply played (sp.cooldown)
            const ClipTiming ct = clip_timing(o.id, -1, s.attack_anim,
                                              static_cast<uint32_t>(std::max(0, s.cls == C::ArcSweep ? s.anim_sub_index : sp.cooldown)));
            const float anim = static_cast<float>(frame - sp.next) * ct.rate * s.anim_speedup;
            // the hold ends at the animation end, or with the last frame-numbered event when there is no clip
            const bool ended = ct.count <= 0.0f || anim >= ct.end;
            // r3h t04 (§4.14 "What else ends them"): the attack clip the apply recorded was replaced (a clip started outside
            // the ability system: external_play) -> abort before any frame event: Generic / Eat play the default idle and
            // release, Arc only releases. Only with clip data and a resolved type (a record was made at the apply).
            const int32_t attack_type = anim_type_of(s.attack_anim);
            if (attack_type >= 0 && ct.count > 0.0f && (o.anim_type != attack_type || o.anim_start != sp.next)) {
                if (s.cls != C::ArcSweep && !o.dead) {
                    AbilityAnimPlay p;
                    p.id = o.id;
                    p.type = kAbilityPlayDefaultIdle;
                    p.frame = frame;
                    anim_plays_.push_back(p);
                }
                remove_special(o, sp, frame);
                return;
            }
            if (s.cls == C::GenericAttack) {
                if (sp.phase == 0 && anim >= static_cast<float>(s.damage_frame)) {
                    sp.phase = 1;  // hit
                    if (alive_unit(sp.target)) {
                        DamageRequest r;
                        r.victim = sp.target;
                        r.amount = max_health_and_shield(sp.target) * s.damage_percentage + s.damage_amount;
                        r.damage_type = s.damage_type;
                        r.source = o.id;
                        combat_->take_damage(r, frame);
                    }
                }
                if (sp.phase == 1 && ended && !o.dead) remove_special(o, sp, frame);
                return;
            }
            if (s.cls == C::EatAttack) {
                if (sp.phase == 0 && anim >= static_cast<float>(s.attachment_frame)) {
                    sp.phase = 1;  // grab: the victim is held (its targeting off) [port: no bone attachment / re-own]
                    if (alive_unit(sp.target)) {
                        stop_order(sp.target, frame);
                        // r3h t04 (§4.14 Eat): the victim loops Target_Grabbed_Animation (0xFFFF, blend 0), else Idle index 0
                        if (!queue_play(sp.target, anim_type_of(s.grabbed_anim), kDrawVariant, true, 0.0f, 1.0f, frame))
                            queue_play(sp.target, 0, 0, true, 0.0f, 1.0f, frame);
                    }
                }
                if (sp.phase == 1 && anim >= static_cast<float>(s.destruction_frame)) {
                    sp.phase = 2;  // destroyed
                    if (alive_unit(sp.target)) {
                        DamageRequest r;
                        r.victim = sp.target;
                        r.amount = 1000000.0f;
                        r.damage_type = s.damage_type;
                        r.source = o.id;
                        combat_->take_damage(r, frame);
                    }
                    if (o.combat_unit && !o.dead) {
                        const float mh = combat_->max_health(o.id);
                        combat_->set_health(o.id, std::min(mh, combat_->health(o.id) + s.health_per_victim));
                    }
                }
                if (sp.phase == 2 && ended && !o.dead) remove_special(o, sp, frame);
                return;
            }
            // Arc_Sweep: from Begin_Applying_Damage_Frame each update damages the accepted objects in this update's
            // slice of the arc whose (2-D distance - radius) is in [Arc_Min, Arc_Max] (within 1.5 x Arc_Max).
            if (sp.phase == 1) {  // swept: held until the animation end
                if (ended) remove_special(o, sp, frame);
                return;
            }
            if (anim < static_cast<float>(s.begin_damage_frame)) return;
            const float step = s.sweep_time > 0.0f
                                   ? static_cast<float>(std::max(1, interval_of(s))) * (s.arc_width / s.sweep_time) /
                                         static_cast<float>(fps) * s.anim_speedup
                                   : s.arc_width;
            const float a0 = sp.radius;
            const float a1 = s.right_to_left ? a0 - step : a0 + step;
            const float lo = std::min(a0, a1), hi = std::max(a0, a1);
            const Vec3 f = o.combat_unit ? combat_->facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
            for (size_t i = 0; i < combat_->unit_count(); ++i) {
                const ObjectId u = combat_->unit_id_at(i);
                if (!class_accepts(o, s, u, frame)) continue;
                if (std::find(sp.victims.begin(), sp.victims.end(), u) != sp.victims.end()) continue;
                const Vec3 up = combat_->position(u);
                const float d = combat::distance_xy(me, up) - combat_->data().units[combat_->desc_index(u)].radius;
                if (d > 1.5f * s.arc_max || d < s.arc_min || d > s.arc_max) continue;
                const float b = bearing_deg(f, me, up);
                if (b < lo || b > hi) continue;
                sp.victims.push_back(u);
                DamageRequest r;
                r.victim = u;
                r.amount = max_health_and_shield(u) * s.damage_percentage + s.damage_amount;
                r.damage_type = s.damage_type;
                r.source = o.id;
                combat_->take_damage(r, frame);
                if (o.dead) return;
            }
            sp.radius = a1;
            if (std::abs(a1) >= 0.5f * s.arc_width || step <= 0.0f) {
                sp.phase = 1;
                if (ended) remove_special(o, sp, frame);
            }
            return;
        }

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

        case C::DrainLife: {  // per frame each victim takes DPS / FPS; Should_Heal heals the owner by the same
            sp.counter = dec_wrap(sp.counter);
            const float per = s.damage_per_second / static_cast<float>(fps);
            bool any = false;
            for (ObjectId v : sp.victims) {
                if (!alive_unit(v)) continue;
                if (s.charging_time > 0.0f && combat::distance_xy(me, combat_->position(v)) > s.targets_radius) {
                    sp.counter = 0;  // a victim leaving the radius ends it (charging variant)
                    break;
                }
                any = true;
                DamageRequest r;
                r.victim = v;
                r.amount = per;
                r.kind = s.charging_time > 0.0f ? kKind4 : kKind16;
                r.source = o.id;
                combat_->take_damage(r, frame);
                if (o.dead) return;
                if (s.should_heal && o.combat_unit) {
                    const float mh = combat_->max_health(o.id);
                    if (combat_->health(o.id) < mh) combat_->set_health(o.id, std::min(mh, combat_->health(o.id) + per));
                }
            }
            if (sp.counter <= 0 || !any) remove_special(o, sp, frame);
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

        case C::Spawn: {  // mcx4 t06 (Spawn_Ability update 0x71e290 [H], §14; phases at the apply above)
            const ObjectId bomber = sp.victims.empty() ? kNoObject : sp.victims.front();
            if (sp.phase == 1) {
                if (frame < sp.next) return;
                if (!alive_unit(sp.target)) {  // the target is gone: nothing is spawned; the release stamp
                    sp.frames = static_cast<int32_t>(frame);
                    sp.phase = 0;
                    remove_special(o, sp, frame);
                    return;
                }
                SpawnRequest q;
                q.purpose = SpawnPurpose::Bomber;
                q.object_type = s.spawn_type;
                q.position = me;
                if (!s.spawn_bone.empty() && host_.bone_position) {
                    Vec3 bp;
                    if (host_.bone_position(o.id, s.spawn_bone, bp) >= 0) q.position = bp;
                }
                q.facing = o.combat_unit ? combat_->facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
                q.owner = o.owner;
                q.source = o.id;
                q.target = sp.target;
                q.ability_type = sp.trigger;
                request_spawn(q);
                sp.phase = 2;
                return;
            }
            if (sp.phase == 2) {  // [port] the host binds the bomber in the frame of the request: none came, so no bomber
                sp.frames = static_cast<int32_t>(frame);
                sp.phase = 0;
                remove_special(o, sp, frame);
                return;
            }
            if (!alive_unit(bomber)) {  // [L] a bomber killed before it stopped: no explosion (spawn_object_removed clears it)
                sp.victims.clear();
                sp.frames = static_cast<int32_t>(frame);
                sp.phase = 0;
                remove_special(o, sp, frame);
                return;
            }
            if (sp.phase == 3) {
                // Issue_Auto_Target at the target and a coordinator Move_To it. [port] issued one update after the creation
                // (the bomber exists only after this tick's host pass); a gone target leaves the bomber standing, so it
                // detonates at the next stop test.
                if (alive_unit(sp.target)) {
                    combat_->order_attack(bomber, sp.target);
                    move_order(bomber, combat_->position(sp.target), frame, sp.trigger);
                }
                sp.phase = 4;
                sp.next = frame;
                return;
            }
            // phase 4: the bomber detonates once it has stopped moving. [port] not before 2 frames after the orders (the
            // move starts with the host's movement pass).
            const bool bomber_moving = host_.moving ? host_.moving(bomber) : combat_->moved(bomber);
            if (frame > sp.next + 1 && !bomber_moving) remove_special(o, sp, frame);
            return;
        }

        case C::BuzzDroids:
        case C::Summon:
        case C::Radioactive: {
            if (frame < sp.next) return;
            if (s.spawn_type >= 0) {
                SpawnRequest q;
                q.purpose = SpawnPurpose::Summon;
                q.object_type = s.spawn_type;
                q.position = sp.point;
                q.facing = o.combat_unit ? combat_->facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
                q.owner = o.owner;
                q.source = o.id;
                q.ability_type = sp.trigger;
                request_spawn(q);
            }
            remove_special(o, sp, frame);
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
