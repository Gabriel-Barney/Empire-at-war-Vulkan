// OI abilities - special-ability class bodies of legacy docs/re/TACTICAL_GAPS.md §2.3 (the classes FoC / Thrawn's Revenge
// use beyond the S9 set): accepts-target templates, apply / update / remove per class. Victim scans walk the combat
// units in ascending id (port rule for GOM / query order).
//
// Animation-driven timings (legacy docs/re/ABILITIES_HARDPOINTS.md §4.13 [port]): the sim never reads a playing clock. A clip
// position is a pure function of the sim frames n since the clip started: n x rate x speed, rate = clip fps / 30 (the
// sim animation's clock, anim_state.hpp) and speed = Attack_Animation_Speedup (1 for the other clips). "At animation
// frame N" (Damage_Frame_Number, Begin_Applying_Damage_Frame, Attachment_Frame, Target_Destruction_Frame, Spawn_Frame,
// Fire_Frame) = the first update whose position >= N. "At the animation end" = position >= max(count - 2, 0), where a
// one-shot finishes. Frame count and fps come from the model's clip data through AbilityHost::anim_clip (clip_timing);
// without a clip (no host, no model, no such clip) rate is 1 and each end falls back: melee / grenade end at their last
// frame-numbered event, Hack (HACKING 0x5a) / Repair (REPAIRING 0x5b) after kHackFrames, the Berserker damage window is always open.
//
// Synced draws (exactly these, in apply order): one per apply attempt that passed the range test for the chance
// classes (Arc_Sweep / Generic / Eat: draw <= chance; Earthquake / Telekinesis / Vehicle_Thief / Whirlwind: draw <
// chance; a chance of 0 refuses without drawing for the melee classes), two per mine (angle, radius), two per Confuse
// victim (CONFUSE destination).
#include "ability_classes_internal.hpp"

namespace alamo::tactical::abilities {

using combat::DamageRequest;
using combat::HardpointKind;
using combat::ModList;
using namespace class_detail;

namespace {

// cu8f t06 (CU8F_T04_T06_RE §3.4): 0x20acd0 - the yaw of an XY direction in degrees, [0, 360); 0 when it is null.
float yaw_deg_of(float dx, float dy) {
    if (dx == 0.0f && dy == 0.0f) return 0.0f;
    float a = dmath::atan2(dy, dx) * (180.0f / dmath::kPiF);
    if (a < 0.0f) a += 360.0f;
    if (a >= 360.0f) a -= 360.0f;
    return a;
}
// 0x20af60's difference: wrapped to (-180, 180] (inputs in [0, 360)).
float wrap_deg(float d) {
    if (d > 180.0f) d -= 360.0f;
    if (d <= -180.0f) d += 360.0f;
    return d;
}

}  // namespace

AbilitySystem::ClipTiming AbilitySystem::clip_timing(ObjectId id, int32_t anim_type, std::string_view anim_name,
                                                     uint32_t variant) const {
    ClipTiming t;
    if (!host_.anim_clip || (anim_type < 0 && anim_name.empty())) return t;
    uint32_t count = 0;
    float fps = 0.0f;
    if (!host_.anim_clip(id, anim_type, anim_name, variant, count, fps) || count == 0 || !(fps > 0.0f)) return t;
    t.rate = fps / 30.0f;
    t.count = static_cast<float>(count);
    t.end = count >= 2 ? static_cast<float>(count - 2) : 0.0f;
    return t;
}

// OI follow-up t01 (ABILITIES_HARDPOINTS §4.14 [port]): the owner's primary slot as far as the sim knows it. Only the
// ability system's own plays (and non-overlay weapon shots of melee owners) are recorded; a play without clip data leaves
// the record unchanged, so headless runs without models keep "none" and every gate passes.
int32_t AbilitySystem::anim_type_of(std::string_view anim_name) const {
    return (host_.anim_type && !anim_name.empty()) ? host_.anim_type(anim_name) : -1;
}

uint32_t AbilitySystem::variant_count(ObjectId id, int32_t type) const {
    if (type < 0) return 0;
    if (host_.anim_variants) return host_.anim_variants(id, type);
    return clip_timing(id, type, {}, 0).count > 0.0f ? 1u : 0u;  // [port] unset: one variant when the clip exists
}

uint32_t AbilitySystem::resolve_variant(ObjectId id, int32_t type, uint32_t variant) {
    // r3h t03 (§4.15): index 0xFFFF = one synced Get_Int(0, n - 1) when the model has n >= 2 variants (0x1ffb40 returns at
    // once for one variant; no clip: no draw); an explicit index is kept.
    if (variant != kDrawVariant) return variant;
    const uint32_t n = variant_count(id, type);
    return n >= 2 ? static_cast<uint32_t>(draw_int(0, static_cast<int32_t>(n) - 1)) : 0u;
}

uint32_t AbilitySystem::play_anim(Obj& o, int32_t type, std::string_view anim_name, uint32_t variant, bool loop, float speed,
                                  uint8_t then, uint32_t frame, float blend, bool direct) {
    // Returns the variant played (the drawn one for 0xFFFF), 0 when nothing played.
    // r3h review: a closing play (FB / FTK release, Force_Revel_End) the model lacks ends the hold in the record - the
    // world keeps its last clip, and a record still holding would gate the locomotor / IDLE for good.
    const auto closing_failed = [&o, then, frame] {
        if ((then == kAnimIdleLoop0 || then == kAnimIdleService) && o.anim_type >= 0 && o.anim_then == kAnimHoldLoop) {
            o.anim_type = -1;
            o.anim_start = frame;
            o.anim_then = kAnimStay;
        }
        return 0u;
    };
    if (type < 0) type = anim_type_of(anim_name);
    if (type < 0) return closing_failed();
    if (variant == kDrawVariant && variant_count(o.id, type) == 0) return closing_failed();  // no clip: no draw
    variant = resolve_variant(o.id, type, variant);
    const ClipTiming ct = clip_timing(o.id, type, {}, variant);
    if (ct.count <= 0.0f) return closing_failed();  // the model lacks the clip: the play returns 0, the record stays
    o.anim_type = type;
    o.anim_start = frame;
    o.anim_rate = ct.rate * speed;
    o.anim_end = ct.end;
    o.anim_loop = loop ? 1 : 0;
    o.anim_then = then;
    if (then == kAnimWeaponShot) return variant;  // the host's weapon behaviour played it already
    AbilityAnimPlay p;
    p.id = o.id;
    p.type = type;
    p.variant = variant;
    p.loop = loop ? 1 : 0;
    p.direct = direct ? 1 : 0;
    p.blend = blend;
    p.speed = speed;
    p.frame = frame;
    anim_plays_.push_back(p);
    return variant;
}

bool AbilitySystem::queue_play(ObjectId id, int32_t type, uint32_t variant, bool loop, float blend, float speed, uint32_t frame,
                               bool only_from_idle) {
    if (type < 0 || variant_count(id, type) == 0) return false;  // no clip: the play returns 0 (and draws nothing)
    AbilityAnimPlay p;
    p.id = id;
    p.type = type;
    p.variant = resolve_variant(id, type, variant);
    p.loop = loop ? 1 : 0;
    p.blend = blend;
    p.speed = speed;
    p.frame = frame;
    p.only_from_idle = only_from_idle ? 1 : 0;
    anim_plays_.push_back(p);
    return true;
}

void AbilitySystem::anim_follow_ups(uint32_t frame, SimRng& rng) {
    // r3h t01 (§4.14 sequences, §4.15): a one-shot of the record that finishes at `frame` (the first frame its view reports
    // finished) gets what follows it - the hold loop (type + 1, 0xFFFF, blend 0.1), the Idle loop (FB / FTK release end) or
    // the default idle - in ascending object id. [port] played at the finish frame (retail: the class's next update, every
    // 3 frames for Earthquake / Telekinesis).
    SimRng* const saved = rng_;
    rng_ = &rng;
    const auto finished_at = [](const Obj& o, uint32_t f) {
        const float n = f > o.anim_start ? static_cast<float>(f - o.anim_start) : 0.0f;
        return n * o.anim_rate >= o.anim_end;
    };
    for (Obj& o : objs_) {
        if (o.anim_type < 0 || o.anim_loop || o.dead || frame < o.anim_start) continue;
        if (!finished_at(o, frame) || (frame > o.anim_start && finished_at(o, frame - 1))) continue;
        switch (o.anim_then) {
            case kAnimHoldLoop:
                // r3h review: no hold clip - the world keeps the finished begin clip; the record shows it finished
                // (not a hold the world never played, which observe_clip would take for a replacement)
                if (!queue_play(o.id, o.anim_type + 1, kDrawVariant, true, 0.1f, 1.0f, frame)) o.anim_then = kAnimStay;
                break;
            case kAnimIdleLoop0: queue_play(o.id, 0, kDrawVariant, true, 0.2f, 1.0f, frame); break;
            case kAnimIdle: {
                AbilityAnimPlay p;
                p.id = o.id;
                p.type = kAbilityPlayDefaultIdle;
                p.frame = frame;
                anim_plays_.push_back(p);
                break;
            }
            default: break;
        }
    }
    rng_ = saved;
}

bool AbilitySystem::ability_clip_running(ObjectId id, uint32_t frame) const {
    const Obj* o = obj(id);
    if (!o || o->anim_type < 0 || o->anim_then == kAnimWeaponShot) return false;
    const AnimView v = anim_before(*o, frame);
    return v.type >= 0 && !v.finished;
}

// ledger: consumes Hack_Ability.Team_Member_With_Ability
ObjectId AbilitySystem::acting_member(const Obj& o, const SpecialAbilityDesc& s) const {
    // MCX4_T10_RE_ANSWERS §15: slot 10 gives the resolved Team_Member_With_Ability type only for a user in a team; slot 11
    // the first member of that type in the team container's list. [port] A container user looks in its own list.
    if (s.team_member_type < 0) return o.id;
    const Obj* team = o.is_container ? &o : (o.container != kNoObject ? obj(o.container) : nullptr);
    if (!team) return o.id;
    for (ObjectId m : team->members) {
        const Obj* mo = obj(m);
        if (mo && !mo->dead && desc(*mo).object_type == s.team_member_type) return m;
    }
    return o.id;
}

void AbilitySystem::observe_clip(ObjectId id, int32_t type, uint32_t frame) {
    const Obj* o = obj(id);
    if (!o || o->anim_type < 0 || o->anim_then == kAnimWeaponShot) return;
    const AnimView v = anim_before(*o, frame);
    if (v.type < 0 || v.finished || v.type == type) return;
    external_play(id, frame);
}

void AbilitySystem::external_play(ObjectId id, uint32_t frame) {
    // r3h t04 (§4.14 "What else ends them"): the record no longer shows the ability's clip; Generic / Arc / Eat test "type !=
    // Attack_Animation" at their next update and abort (Generic / Eat: default idle and release; Arc: release only).
    Obj* o = obj(id);
    if (!o || o->anim_type < 0) return;
    const bool spin = o->anim_type == kAnimBerserk;
    o->anim_type = -1;
    o->anim_start = frame;
    o->anim_then = kAnimStay;
    // r3h t03 (0x3a92f0): a request other than Idle / Attack / Attack Idle / SpinMove while the Berserker runs ends the
    // ability first (its removal with reason 3: no closing spin). The world played that clip in place of the SpinMove.
    if (spin)
        for (SpecialState& sp : o->specials)
            if (sp.applied && data_->specials[sp.desc].cls == C::Berserker) {
                remove_special(*o, sp, frame);
                break;
            }
}

AbilitySystem::AnimView AbilitySystem::anim_view(const Obj& o, uint32_t frame) const {
    AnimView v;
    if (o.anim_type < 0) return v;
    v.type = o.anim_type;
    if (o.anim_loop) return v;  // a loop never finishes
    // One-shot: finished from the first advance with position >= count - 2 (a clip does not move in its play frame).
    const float n = frame > o.anim_start ? static_cast<float>(frame - o.anim_start) : 0.0f;
    if (!(n * o.anim_rate >= o.anim_end)) return v;
    switch (o.anim_then) {
        case kAnimIdle:  // the update that saw it finish played the idle
        case kAnimIdleLoop0:
        case kAnimIdleService:
        case kAnimWeaponShot: v.type = -1; break;
        case kAnimHoldLoop: v.type = o.anim_type + 1; break;  // begin -> hold loop
        default: v.finished = true; break;
    }
    return v;
}

bool AbilitySystem::class_state(const Obj& o, SpecialClass cls) const {
    for (const SpecialState& sp : o.specials)
        if (sp.applied && data_->specials[sp.desc].cls == cls) return true;
    return false;
}

bool AbilitySystem::target_affected(ObjectId target, SpecialClass cls, ObjectId except) const {
    // 0x6331b0 / 0x63efa0: the target behaviour's state is neither 0 (idle) nor 3 (ramping out after a removal). [port] The
    // state lives on the user's SpecialState, so "affected" is an applied effect of that class aimed at the target.
    for (const Obj& u : objs_) {
        if (u.id == except || u.dead) continue;
        for (const SpecialState& sp : u.specials)
            if (sp.applied && sp.target == target && data_->specials[sp.desc].cls == cls) return true;
    }
    return false;
}

bool AbilitySystem::anim_busy(const Obj& o, uint32_t frame) const {
    // 0x39a350: OR of the owner's abilities' type-only tests (the mode is ignored). Earthquake / Telekinesis / Lightning /
    // Generic / Eat count in land only; Arc_Sweep by its applied state in any mode. Eat also counts its
    // Target_Grabbed_Animation (+0x1d0) [M intent].
    if (class_state(o, C::ArcSweep)) return true;
    if (cfg_.mode != GameMode::Land) return false;
    const int32_t type = anim_before(o, frame).type;
    if (type < 0) return false;
    for (const SpecialState& sp : o.specials) {
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        switch (s.cls) {
            case C::Earthquake:
                if (type >= kAnimFbAttack && type <= kAnimFbRelease) return true;
                break;
            case C::Telekinesis:
                if (type >= kAnimFtkAttack && type <= kAnimFtkRelease) return true;
                break;
            case C::ForceLightning:
                if (type == kAnimFlAttack) return true;
                break;
            case C::GenericAttack:
            case C::EatAttack:
                if (type == anim_type_of(s.attack_anim)) return true;
                if (s.cls == C::EatAttack && type == anim_type_of(s.grabbed_anim)) return true;
                break;
            default: break;
        }
    }
    return false;
}

bool AbilitySystem::locked(const Obj& o) const {
    return o.immobilize > 0 || (host_.movement_locked && host_.movement_locked(o.id));
}

void AbilitySystem::snap_face(Obj& o, ObjectId target) {
    // S8 t10 (LOB_SOLVER §3.5 "Facing at apply", Grenade_Attack 0x700860 / Remote_Bomb 0x719c90): angles 0x20acd0 from the
    // unit to the target's RAW position (no Ranged_Target_Z_Adjust; roll and pitch 0), snapped at once by 0x3a8710 (no turn
    // rate). Skipped while obj +0x3a0 & 0x10 (weapons disabled / stunned). Not re-faced at the throw, not restored after.
    if (o.weapons_disabled || !host_.snap_yaw || target == kNoObject || !combat_->has_unit(target)) return;
    const Vec3 a = position(o), b = combat_->position(target);
    const float dx = b.x - a.x, dy = b.y - a.y;
    if (dx == 0.0f && dy == 0.0f) return;  // [port] no direction: the facing is kept
    const float yaw = dmath::atan2(dy, dx) * (180.0f / dmath::kPiF);
    host_.snap_yaw(o.id, yaw);
    if (o.combat_unit && combat_->has_unit(o.id)) {  // the combat facing at once (the host re-pushes it every tick)
        float s = 0.0f, c = 1.0f;
        dmath::sincos(yaw * (dmath::kPiF / 180.0f), s, c);
        combat_->set_facing(o.id, Vec3{c, s, 0.0f});
    }
}

void AbilitySystem::super_laser_turn(Obj& o, const SpecialAbilityDesc& s, ObjectId target) {
    // cu8f t06 (CU8F_T04_T06_RE §3.4 [H]; TSW facing step 0x42b4e0 -> Turn_Toward 0x3abe40): yaw only, the error wrapped
    // to (-180, 180] and clamped to +-rate degrees per step; rate <= 0 = the type's turn rate (0x372560: Max_Rate_Of_Turn x
    // the mode multiplier). [port] the step runs in the Super_Laser update (the TSW service is not this system's) and the
    // new yaw goes through the host's snap (as snap_face) plus the combat facing.
    if (!o.combat_unit || !combat_->has_unit(o.id) || !alive_unit(target)) return;
    const Vec3 a = combat_->position(o.id), b = combat_->position(target), f = combat_->facing(o.id);
    const float own = yaw_deg_of(f.x, f.y);
    float rate = s.turn_rate;
    if (rate <= 0.0f) {
        const combat::CombatConfig& cc = combat_->config();
        rate = combat_->data().units[combat_->desc_index(o.id)].turn_rate *
               (cc.mode == GameMode::Space ? cc.turn_multiplier_space : cc.turn_multiplier_land);
    }
    const float step = std::clamp(wrap_deg(yaw_deg_of(b.x - a.x, b.y - a.y) - own), -rate, rate);
    if (!(step != 0.0f)) return;
    const float yaw = own + step;
    if (host_.snap_yaw) host_.snap_yaw(o.id, yaw);
    float sn = 0.0f, cs = 1.0f;
    dmath::sincos(yaw * (dmath::kPiF / 180.0f), sn, cs);
    combat_->set_facing(o.id, Vec3{cs, sn, 0.0f});
}

bool AbilitySystem::super_laser_in_cone(const Obj& o, const SpecialAbilityDesc& s, ObjectId target) const {
    // cu8f t06 (§3.4, update 0x715450): yaw to the target (0x20acd0, XY) against the owner's yaw (obj +0x8c), |wrapped
    // difference| <= Firing_Cone; a cone of 90 or more reads as 0.01.
    if (!alive_unit(target)) return false;
    const Vec3 a = position(o), b = combat_->position(target);
    const Vec3 f = o.combat_unit ? combat_->facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
    const float cone = s.firing_cone >= 90.0f ? 0.01f : s.firing_cone;
    return std::abs(wrap_deg(yaw_deg_of(b.x - a.x, b.y - a.y) - yaw_deg_of(f.x, f.y))) <= cone;
}

void AbilitySystem::lock_pair(Obj& o, uint8_t flag, bool lock, uint32_t frame) {
    // OI follow-up t04 (A1_READINGS §28.9 table): one caller's lock / unlock on the shared counter. [port] the flag keeps
    // each pair balanced (the original's unconditional releases are hidden by the clamp at 0).
    if (lock == ((o.lock_flags & flag) != 0)) return;
    o.lock_flags = static_cast<uint8_t>(lock ? (o.lock_flags | flag) : (o.lock_flags & ~flag));
    immobilize(o, lock ? +1 : -1, frame);
}

// ================================================================================================
// accepts-target templates (vfunc +0x28)
// ================================================================================================

bool AbilitySystem::class_accepts(const Obj& o, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame) const {
    (void)frame;
    const bool live = alive_unit(target);
    const bool dummy = target != kNoObject && combat_->has_unit(target) && (combat_->flags(target) & combat::kUnitSkipTargeting);
    const bool foe = live && !dummy && enemy(o.owner, combat_->owner(target));
    // s78n t06 (HERO_CLASH §5.2, TACTICAL_COMBAT §5.4.3 item 3): the hero-clash pairing rule 0x39a540 of the accepts that
    // read +0x3b4 - when the user or the target is in a hero clash, both must be in the same one.
    const auto paired = [&] { return combat_->clash_allows(o.id, target); };
    switch (s.cls) {
        // 0x6eef00 (Arc_Sweep, Concentrate_Fire, Generic_Attack) and the other enemy-target classes: enemy, applicable
        // filter (0x48e290), the pairing rule [port: the model test is not modelled].
        // trl2 t03 (TACTICAL_GAPS §2.3.4): Earthquake 0x6f7510 also needs EARTHQUAKE_TARGET (obj +0x363) and a target the
        // behaviour does not already hold (0x6331b0); Telekinesis 0x6fe400 needs TELEKINESIS_TARGET (obj +0x362) - its
        // not-already-affected test is in the apply (0x6fe1b0).
        case C::Earthquake:
            return foe && combat_->data().units[combat_->desc_index(target)].earthquake_target && target_filter(s, target) &&
                   paired() && !target_affected(target, C::Earthquake, kNoObject);  // the user's own effect counts too
        case C::Telekinesis:
            return foe && combat_->data().units[combat_->desc_index(target)].telekinesis_target && target_filter(s, target) &&
                   paired();
        case C::ArcSweep:
        case C::GenericAttack:
        case C::EatAttack:
        case C::GrenadeAttack:
        case C::ForceLightning:
        case C::LeechShields:
        case C::SuperLaser:
        // Hack 0x6fd610 (TACTICAL_COMBAT §5.4.1): enemy of the user's owner, the filter, a model, the pairing rule; no
        // alive / kind / range test [port: "has a model" stands as a live, targetable combat unit].
        case C::Hack:
        case C::FlameThrower:
        case C::Cable:
        case C::MaximumFirepower: return foe && target_filter(s, target) && paired();
        // Drain_Life / Vehicle_Thief / Infection / Saber_Throw accepts do not read +0x3b4 (HERO_CLASH §5.2 table).
        case C::DrainLife:
        case C::VehicleThief:
        case C::Infection:
        case C::SaberThrow: return foe && target_filter(s, target);
        case C::Berserker:  // enemy, not a projectile, has a locomotor, filter; "both 0, or pairing"
            return foe && combat_->data().units[combat_->desc_index(target)].has_locomotor && target_filter(s, target) &&
                   paired();
        case C::TacticalBribe: return bribe_accepts(o, target);  // 0x5b0f70: never the filter (§5.4.1)
        case C::Repair:  // [inferred]; 0x70ca40 pairing rule
            return live && !dummy && allied(o.owner, combat_->owner(target)) && target_filter(s, target) && paired();
        case C::CancelSpecial: {  // cu8f t01, 0x6f4060: the target has a SAP and is not friendly (enemy or neutral; self and
            // allies refused). No range or type filter. [port] "has a SAP" = an object of this system that is not dead.
            // "friendly" is 0x39a2c0 (relation 0, `friendly`), so a neutral target is accepted.
            const Obj* t = obj(target);
            return t && !t->dead && !friendly(o.owner, t->owner);
        }
        // 0x712770 (Proximity_Mines, Buzz_Droids, Corrupt_Systems, Summon, Radioactive): the MARKER dummy point object
        // [port: or a live target / none - positions come with the command-57 dummy].
        // mcx4 t06 (Spawn_Ability accepts-target 0x71e1d0, §14): a live object hostile to the user's owner. [port] "not a
        // projectile, not dying, has a model" = a live combat unit.
        case C::Spawn: return live && enemy(o.owner, combat_->owner(target));
        case C::ProximityMines:
        case C::BuzzDroids:
        case C::Summon:
        case C::Radioactive:
        case C::RemoteBomb:
        case C::CorruptSystems: return target == kNoObject || dummy || live;
        // 0x592e30: self or no target (Whirlwind / Confuse / Stun waves also take the auto-use target [port]).
        case C::ForceWhirlwind:
        case C::ForceConfuse:
        case C::StunWave: return target == kNoObject || target == o.id || dummy || live;
        case C::ClusterBomb:
        case C::ShieldFlare:
        case C::Blast:
        case C::ForceCloak: return target == kNoObject || target == o.id || dummy;
        default: return true;
    }
}

float AbilitySystem::bribe_cost(const Obj& o, ObjectId target) const {
    // 0x5b0ec0(U, T): c = T's Tactical_Bribe_Cost (int); c <= 1 -> 0; else c x the user type's corrupted / uncorrupted
    // modifier by the battle planet. T = the team container of a member, else the target. -1: no cost data anywhere
    // ([port] hosts without the field; the cost gate and the payment are skipped).
    const Obj* x = obj(target);
    if (!x) return -1.0f;
    const Obj* t = x->container != kNoObject ? obj(x->container) : nullptr;
    const AbilityObjectDesc* td = t ? &data_->objects[t->desc] : nullptr;
    // [inferred] a container desc without the value falls back to the member's (the port's "Team" container type may not
    // carry its representative type's fields).
    if (!td || td->tactical_bribe_cost < 0) td = &data_->objects[x->desc];
    if (td->tactical_bribe_cost < 0) return -1.0f;
    if (td->tactical_bribe_cost <= 1) return 0.0f;
    const AbilityObjectDesc& ud = data_->objects[o.desc];
    const bool corrupted = host_.battle_planet_corrupted && host_.battle_planet_corrupted();
    return static_cast<float>(td->tactical_bribe_cost) * (corrupted ? ud.bribe_modifier_corrupted : ud.bribe_modifier_uncorrupted);
}

bool AbilitySystem::bribe_accepts(const Obj& o, ObjectId target) const {
    // TacticalBribeAbilityClass +0x28 (0x5b0f70, TACTICAL_COMBAT §5.4.1). The Applicable_* / Excluded_* tags are never read.
    // 1. a target with a model [port: a combat unit known here]; 7. +0x3a0 bits 0x40 (dying / dead), 0x80 (death clone,
    //    always with 0x40) and 0x02 (destroyed / removed) clear (§5.4.3 item 2) [port: alive covers all three].
    if (target == kNoObject || target == o.id || !combat_->has_unit(target) || !alive_unit(target)) return false;
    const Obj* x = obj(target);
    if (!x || x->dead) return false;
    // 2. an enemy of the user's owner (0x39a450: the target's owner, a team member's through its container [port: the
    //    combat owner, which change_owner keeps equal to the container's]).
    if (!enemy(o.owner, combat_->owner(target))) return false;
    // 3. not already converted by a convert projectile (+0x3a2 & 0x04, §5.4.3 item 5; bribe / hack never set it).
    if (combat_->flags(target) & combat::kUnitConverted) return false;
    // 4. T = the team container of a member (0x39b1a0), else the target.
    const Obj* t = x->container != kNoObject ? obj(x->container) : nullptr;
    if (!t) t = x;
    const AbilityObjectDesc& td = data_->objects[t->desc];
    const AbilityObjectDesc& xd = data_->objects[x->desc];
    // 5. cost > 0 (c <= 1 rejects). -1 = no cost data [port]: no gate.
    const float cost = bribe_cost(o, target);
    if (cost >= 0.0f && !(cost > 0.0f)) return false;
    // 6. 0x395c10(T, all categories), in order (HERO_CLASH §7.3): CategoryMask != 0 ([inferred] a container desc with
    //    mask 0 uses the member's); not a vehicle taken over by a vehicle thief (T +0x3a2 & 0x08, §5.4.3 item 5);
    //    no PROXIMITY_MINE; Friendly_Damage_Amount <= 0; not Is_Named_Hero ([inferred] the member's flag counts too);
    //    T is not a build pad holding a live under-construction or finished object (+0x150, §5.4.3 item 1: the
    //    host's pad state; no vanilla effect, no shipped pad has a Tactical_Bribe_Cost > 1).
    const ObjectId tid = t != x ? x->container : target;
    uint64_t mask = td.category_mask;
    if (mask == 0 && t != x) mask = xd.category_mask;
    if (mask == 0) mask = combat_->data().units[combat_->desc_index(target)].category_mask;
    if (mask == 0) return false;
    if (combat_->has_unit(tid) && (combat_->flags(tid) & combat::kUnitStolenVehicle)) return false;
    if (td.proximity_mine || xd.proximity_mine) return false;
    if (td.friendly_damage_amount > 0.0f) return false;
    if (td.named_hero || xd.named_hero) return false;
    if (host_.occupied_build_pad && host_.occupied_build_pad(tid)) return false;
    return true;
}

bool AbilitySystem::range_ok(const Obj& o, const SpecialAbilityDesc& s, ObjectId target, bool with_container) const {
    if (target == kNoObject || target == o.id || !combat_->has_unit(target)) return true;
    const Obj* x = with_container ? obj(target) : nullptr;
    return in_range(o, s, target, x ? x->container : kNoObject);
}

}  // namespace alamo::tactical::abilities
