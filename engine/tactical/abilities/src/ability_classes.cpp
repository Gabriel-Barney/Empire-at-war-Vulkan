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
#include <algorithm>
#include <array>
#include <cmath>

#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"

namespace alamo::tactical::abilities {

using combat::DamageRequest;
using combat::HardpointKind;
using combat::ModList;

namespace {
using C = SpecialClass;
constexpr float kDegToRad = 0.017453292519943295f;
constexpr uint8_t kKind2 = 2, kKind3 = 3, kKind4 = 4, kKind5 = 5, kKind16 = 0x16;
constexpr uint8_t kCablePulling = 3, kCableWrapping = 4, kCableParalyzed = 5;  // CableAttack states (+0x138)
constexpr uint8_t kKindCableAttack = 8;                                         // Damage_Cable_Attack
constexpr int32_t kHackFrames = 60;  // [port] Hack / Repair animation 0x5a length without a clip (§4.13 fallback)
constexpr int32_t kAnimHacking = 0x5a;    // Hack (TACTICAL_GAPS §2.3.10)
constexpr int32_t kAnimRepairing = 0x5b;  // Repair (RepairAbility apply 0x70c580 / update 0x70cb90, REPAIRING)
constexpr int32_t kAnimBerserk = 0x68;  // Berserker (TACTICAL_GAPS §2.3.2)
constexpr int32_t kAnimFwAttack = 0x1f;     // Force_Whirlwind victims (TACTICAL_GAPS §2.3.7)
constexpr int32_t kAnimContaminate = 0x70;  // Radioactive_Contaminate's throw (CU8K_T02_T06_RE §2)
constexpr int32_t kAnimHeal = 0x76;         // Force_Healing harm (TACTICAL_GAPS §2.3.1)
constexpr int32_t kAnimFlameAttack = 0x2d;  // Personal_Flame_Thrower (0x705e50)
constexpr int32_t kAnimAttack = 5;      // Super_Laser (TACTICAL_GAPS §2.3.9), weapon shots, the Arc / Eat gates
// §4.14: begin / hold / release clips (anim_types.cpp)
constexpr int32_t kAnimFtkAttack = 0x21, kAnimFtkRelease = 0x23;  // Telekinesis
constexpr int32_t kAnimFbAttack = 0x25, kAnimFbRelease = 0x27;    // Earthquake
constexpr int32_t kAnimFlAttack = 0x28;                           // Force_Lightning (Force_Sight's: ability_system.cpp)

int32_t frames_of(float secs, uint32_t fps) { return trunc_i32(static_cast<float>(fps) * secs); }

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

// |angle between the unit's facing and the direction to p| <= deg (XY), via cosines (no acos).
bool facing_within(Vec3 f, Vec3 from, Vec3 p, float deg) {
    const float dx = p.x - from.x, dy = p.y - from.y;
    const float lf = dmath::sqrt(f.x * f.x + f.y * f.y), ld = dmath::sqrt(dx * dx + dy * dy);
    if (!(lf > 0.0f) || !(ld > 0.0f)) return true;
    return (f.x * dx + f.y * dy) / (lf * ld) >= dmath::cos(deg * kDegToRad);
}

// Signed XY bearing (degrees, -180..180) of p relative to the unit's facing.
float bearing_deg(Vec3 f, Vec3 from, Vec3 p) {
    const float a = dmath::atan2(p.y - from.y, p.x - from.x) - dmath::atan2(f.y, f.x);
    float d = a / kDegToRad;
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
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
    switch (s.cls) {
        case C::Spawn: spawn_detonate(o, sp, frame); return;
        case C::FindWeakness:  // #1343 [port]: the mark's entry goes with the ability (retail's removal not traced)
            if (sp.target != kNoObject && alive_unit(sp.target))
                combat_->remove_unit_modifiers_in_list(sp.target, ModList::Defense, o.id, s.name_crc);
            sp.target = kNoObject;
            sp.victims.clear();
            return;
        case C::EnhanceDefense: return;  // s78n t04 (§5.4.4 item 3c): never removed (0x6fae20 is unreachable)
        case C::CombatBonus:
        case C::BattlefieldModifier:
        case C::BasePower:
        case C::Weatherproof:
        case C::RetreatPrevention:
        case C::GarrisonUpgrade:  // tru3 t05
        case C::EnableAbility: aura_off(o, sp, frame); return;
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
        case C::Berserker:  // r3h t03 (remove 0x713710, reason 3): no closing clip; the SpinMove loop runs on in the world
            if (o.anim_type == kAnimBerserk) o.anim_type = -1;  // the record ends (the hold is over)
            break;
        case C::Earthquake:  // §4.14 remove: FB_Release / FTK_Release one-shot, then the idle loop
        case C::Telekinesis:
            play_anim(o, s.cls == C::Earthquake ? kAnimFbRelease : kAnimFtkRelease, {}, kDrawVariant, false, 1.0f, kAnimIdleLoop0, frame,
                      0.2f);
            break;
        default: break;
    }
    sp.applied = 0;
    sp.phase = 0;
    sp.counter = 0;
    sp.victims.clear();
}

// ================================================================================================
// Remote_Bomb toss (legacy docs/re/LOB_SOLVER.md §3.5, §5.1, §5.2)
// ================================================================================================

ObjectId AbilitySystem::remote_bomb_range_target(ObjectId target) const {
    // 0x39b1a0 / obj +0x2b0: a garrisoned target is range-tested through its host.
    if (target == kNoObject || !combat_->has_unit(target) || !(combat_->flags(target) & combat::kUnitGarrisoned)) return target;
    if (!host_.garrison_holder) return target;  // [port] no host query: the target itself
    const ObjectId h = host_.garrison_holder(target);
    return h != kNoObject ? h : target;
}

Vec3 AbilitySystem::remote_bomb_launch(Obj& o, const SpecialAbilityDesc& s, ObjectId target) {
    // Spawn_Projectile launch point L (§5.1, ABILITIES_HARDPOINTS §2.9 "Garrisoned thrower"). A garrisoned
    // thrower whose host lists gun bones: the candidates are the bones (host's current ALT, current pose, table order)
    // whose x-axis yaw lies within 60 degrees of the yaw from the host position to the target's raw position
    // (combat::garrison_bone_within, as combat's garrison_muzzle); n >= 2 -> one synced Get_Int(0, n - 1), n = 1 -> no
    // draw; the chosen bone's translation is L. None within -> the normal muzzle.
    if (o.combat_unit && combat_->has_unit(o.id) && (combat_->flags(o.id) & combat::kUnitGarrisoned) && host_.garrison_holder &&
        host_.garrison_fire_bones && combat_->has_unit(target)) {
        const ObjectId holder = host_.garrison_holder(o.id);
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
// Force_Healing (2.3.1), victim scans
// ================================================================================================

void AbilitySystem::heal_pass(Obj& o, const SpecialAbilityDesc& s, uint32_t frame) {
    // update 0x6fbb20: skipped when garrisoned (+0x3a7) [port: garrison-style objects]; fires when frame >= the
    // object's due frame (+0x25c, shared by its healing abilities); due := now + int(FPS x interval + 0.5).
    if (!o.combat_unit || o.dead) return;
    if (combat_->flags(o.id) & combat::kUnitGarrisoned) return;
    if (frame < o.heal_due) return;
    o.heal_due = frame + static_cast<uint32_t>(trunc_i32(static_cast<float>(cfg_.fps) * s.heal_interval + 0.5f));
    const bool heal = s.heal_amount > 0.0f || s.heal_percent > 0.0f;
    const bool harm = s.heal_amount < 0.0f && s.heal_percent <= 0.0f;
    if (!heal && !harm) return;
    const Vec3 me = position(o);
    // vis1 t06 (ABILITY_PARTICLES §2.1): Target_Particle_Effect on each unit healed / harmed with Heal_Range > 0 (not on
    // a self-healer). Presentation only.
    const auto special = static_cast<uint32_t>(&s - data_->specials.data());
    auto shown = [&](ObjectId u) {
        if (!s.target_particle_effect.empty()) visual(AbilityVisualKind::TargetParticle, frame, o.id, u, special);
    };
    auto fraction = [this](ObjectId id) { return combat_->script_hull(id); };  // combined fraction (0x396e60) [M]
    auto heal_one = [&](ObjectId id) {
        // 0x6fb940: the damaged targetable hardpoint with the LOWEST fraction, else the hull: max x percent + amount + cur.
        int32_t best = -1;
        float best_f = 2.0f;
        for (uint32_t k = 0; k < combat_->hardpoint_count(id); ++k) {
            if (!combat_->hardpoint_targetable(id, k)) continue;
            const float mx = combat_->hardpoint_max(id, k);
            if (!(mx > 0.0f)) continue;
            const float f = combat_->hardpoint_health(id, k) / mx;
            if (f < 1.0f && f < best_f) {
                best = static_cast<int32_t>(k);
                best_f = f;
            }
        }
        if (best >= 0) {
            const auto k = static_cast<uint32_t>(best);
            const float mx = combat_->hardpoint_max(id, k);
            combat_->set_hardpoint_health(id, k, mx * s.heal_percent + s.heal_amount + combat_->hardpoint_health(id, k));
        } else {
            const float mx = combat_->max_health(id);
            const float h = mx * s.heal_percent + s.heal_amount + combat_->health(id);
            combat_->set_health(id, h < mx ? h : mx);
        }
    };
    if (heal) {
        if (!(s.heal_range > 0.0f)) {
            if (fraction(o.id) < 1.0f) heal_one(o.id);
            return;
        }
        ObjectId single = kNoObject;
        float single_f = 0.0f;
        scratch_.clear();
        for (size_t i = 0; i < combat_->unit_count(); ++i) {
            const ObjectId u = combat_->unit_id_at(i);
            // s78n t07 (TACTICAL_GAPS §2.3.1): the candidate is allied (0x39a230: relation 0, `friendly`; not a neutral).
            if (!alive_unit(u) || !friendly(o.owner, combat_->owner(u))) continue;
            if (combat_->flags(u) & (combat::kUnitConverted | combat::kUnitSkipTargeting)) continue;
            if (combat::distance_xy(me, combat_->position(u)) > s.heal_range) continue;
            if (!(s.applicable_categories == 0 && s.applicable_types.empty()) && !target_filter(s, u)) continue;
            const float f = fraction(u);
            if (!(f < 1.0f)) continue;
            if (s.single_target_heal) {
                if (single == kNoObject || f < single_f) {  // strict <, first wins
                    single = u;
                    single_f = f;
                }
            } else {
                scratch_.push_back(u);
            }
        }
        if (s.single_target_heal) {
            if (single != kNoObject) {
                heal_one(single);
                shown(single);
            }
        } else {
            for (ObjectId u : scratch_) {
                heal_one(u);
                shown(u);
            }
        }
        return;
    }
    // harm (vf33 0x6fbc20): enemies in range with health > 0, not garrisoned: Take_Damage(kind 5, -amount); single =
    // the lowest hull fraction.
    ObjectId single = kNoObject;
    float single_f = 0.0f;
    scratch_.clear();
    for (size_t i = 0; i < combat_->unit_count(); ++i) {
        const ObjectId u = combat_->unit_id_at(i);
        if (!alive_unit(u) || !enemy(o.owner, combat_->owner(u))) continue;
        if (combat_->flags(u) & (combat::kUnitGarrisoned | combat::kUnitSkipTargeting)) continue;
        if (!(s.heal_range > 0.0f) || combat::distance_xy(me, combat_->position(u)) > s.heal_range) continue;
        if (!(s.applicable_categories == 0 && s.applicable_types.empty()) && !target_filter(s, u)) continue;
        const float mh = combat_->max_health(u);
        const float f = mh > 0.0f ? combat_->health(u) / mh : 0.0f;
        if (s.single_target_heal) {
            if (single == kNoObject || f < single_f) {
                single = u;
                single_f = f;
            }
        } else {
            scratch_.push_back(u);
        }
    }
    auto harm_one = [&](ObjectId u) {
        DamageRequest r;
        r.victim = u;
        r.amount = -s.heal_amount;
        r.kind = kKind5;
        r.source = o.id;
        combat_->take_damage(r, frame);
    };
    // r3h t01 (TACTICAL_GAPS §2.3.1 "Animation state 0x76 when present"): a harm pass that hits someone plays Heal (0x76)
    // on the owner [M: the owner; 0xFFFF, blend 0, one-shot].
    const bool harmed = s.single_target_heal ? single != kNoObject : !scratch_.empty();
    if (s.single_target_heal) {
        if (single != kNoObject) {
            harm_one(single);
            shown(single);
        }
    } else {
        for (ObjectId u : scratch_) {
            harm_one(u);
            shown(u);
            if (o.dead) return;
        }
    }
    if (harmed && !o.dead) queue_play(o.id, kAnimHeal, kDrawVariant, false, 0.0f, 1.0f, frame);
}

void AbilitySystem::find_weakness_pass(Obj& o, SpecialState& sp, const SpecialAbilityDesc& s, uint32_t frame) {
    // #1343: FindWeaknessAbilityClass update 0x6fb360 (decompiled.c 1234850-1235010) [H unless marked].
    //  1. The owner's per-ability list (+0x100, keyed by the ability name) drops gone objects; still a live one: nothing.
    //  2. Candidates (query 0x2a9ff0 [M: every object of the battle]): a live combat unit that passes the ability's
    //     applicability (0x48e290: Applicable_Unit_Categories / Types) and is an enemy of the owner (0x39a4e0). The kept
    //     one has the largest type Damage (+0xdec); only a strictly larger one replaces it ([port] ascending id stands in
    //     for the query order).
    //  3. 0x3fe810 on the pick: a permanent entry of -Damage_Bonus_Percentage (0x6fb740: a negative one is 0) with the
    //     ability's Stacking_Category, set by source [M: the Defense list, list 0, used as 1 - r; the source is the
    //     owner, keyed here by the ability name CRC where retail passes the owner's type name]. Then the pick joins the
    //     list (0x48cca0 / 0x48e4d0: EffectOn) and 0x392ba0(pick, 4) starts its light pulse (the render's).
    if (!o.combat_unit || o.dead) return;
    if (sp.target != kNoObject) {
        if (alive_unit(sp.target)) return;
        sp.target = kNoObject;
        sp.victims.clear();
    }
    ObjectId best = kNoObject;
    float best_damage = 0.0f;
    const combat::CombatData& cd = combat_->data();
    for (size_t i = 0; i < combat_->unit_count(); ++i) {
        const ObjectId u = combat_->unit_id_at(i);
        if (u == o.id || !alive_unit(u) || !enemy(o.owner, combat_->owner(u))) continue;
        if (!target_filter(s, u)) continue;
        const float d = cd.units[combat_->desc_index(u)].type_damage;
        if (best == kNoObject || d > best_damage) {
            best = u;
            best_damage = d;
        }
    }
    if (best == kNoObject) return;
    const float bonus = s.bonus[static_cast<size_t>(ModList::Damage)];
    combat_->set_unit_modifier(best, ModList::Defense, s.stacking_category, -(bonus > 0.0f ? bonus : 0.0f), combat::kPermanent,
                               s.name_crc, o.id);
    sp.target = best;
    sp.victims.assign(1, best);
    event(AbilityEventKind::EffectOn, sp.trigger, o.id, best, frame);
}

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
