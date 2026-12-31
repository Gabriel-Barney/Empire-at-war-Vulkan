#include "alamo/tactical/abilities/class_host.hpp"

#include <algorithm>
#include <vector>

#include "alamo/core/dmath.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/category_reduce.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "class_rules.hpp"

namespace alamo::tactical::abilities {

using combat::ModList;

const AbilityObjectDesc& ClassHost::desc(const AbilityObject& o) const { return data().objects[o.desc]; }
const SpecialAbilityDesc& ClassHost::desc(const SpecialState& sp) const { return data().specials[sp.desc]; }

bool ClassHost::alive_unit(ObjectId id) const { return combat().alive(id); }
bool ClassHost::enemy(int32_t a, int32_t b) const { return combat().is_enemy(a, b); }
bool ClassHost::not_enemy(int32_t a, int32_t b) const { return a == b || (a >= 0 && b >= 0 && !combat().is_enemy(a, b)); }

const UnitAbilityRecord* ClassHost::own_record(const AbilityObject& o, uint32_t t) const {
    if (t >= kAbilitySlots) return nullptr;
    const int16_t r = o.record[t];
    return r < 0 ? nullptr : &desc(o).unit_abilities[static_cast<size_t>(r)];
}

const UnitAbilityRecord* ClassHost::record_of(const AbilityObject& o, uint32_t t) const {
    // 0x397d90: own slot when U = 1 or not a team container; otherwise the member's record.
    if (ability_type_info(t).per_unit || !o.is_container) return own_record(o, t);
    for (ObjectId m : o.members)
        if (const AbilityObject* mo = obj(m))
            if (!mo->dead)
                if (const UnitAbilityRecord* r = own_record(*mo, t)) return r;
    return own_record(o, t);
}

Vec3 ClassHost::position(const AbilityObject& o) const {
    if (o.combat_unit) return combat().position(o.id);
    for (ObjectId m : o.members)  // container: its first live member [port]
        if (alive_unit(m)) return combat().position(m);
    return Vec3{};
}

float ClassHost::max_health_and_shield(ObjectId id) const {
    // (max tactical health 0x3727a0 + max shield 0x3725f0)
    return combat().max_health(id) + combat().max_shield_of(id);
}

bool ClassHost::moving(const AbilityObject& o) const {
    if (host().moving) return host().moving(o.id);
    if (o.combat_unit) return combat().moved(o.id);  // [port] fallback: position changed since the last tick
    for (ObjectId m : o.members)
        if (alive_unit(m) && combat().moved(m)) return true;
    return false;
}

float ClassHost::own_recharge_bonus(const AbilityObject& o) const {
    // list 9 of the object's own ModifierSet only (owner player's set not merged), with its clamps.
    if (!o.combat_unit) return 0.0f;
    const combat::ModifierSet* set = combat().modifiers_of(o.id);
    return set ? combat::reduce_list(nullptr, set, ModList::AbilityRecharge) : 0.0f;
}

void ClassHost::start_recharge(AbilityObject& o, uint32_t t) {
    const UnitAbilityRecord* r = record_of(o, t);
    if (r && desc(o).countdown) o.cd.start_recharge(t, r->recharge_seconds, own_recharge_bonus(o), config().fps);
}

void ClassHost::deactivate_early(AbilityObject& o, uint32_t t, uint32_t frame) {
    const UnitAbilityRecord* r = record_of(o, t);
    if (!r || !desc(o).countdown) return;
    if (o.cd.deactivate_early(t, r->recharge_seconds, own_recharge_bonus(o), config().fps))
        event(AbilityEventKind::Ready, static_cast<uint8_t>(t), o.id, kNoObject, frame);
}

bool ClassHost::in_nebula_lockout(const AbilityObject& o, uint32_t frame) const {
    if (o.nebula_frame == kNever) return false;
    return static_cast<float>(frame - o.nebula_frame) / static_cast<float>(config().fps) < config().nebula_ability_disable_time;
}

float ClassHost::player_list(int32_t player, PlayerList l) const {
    // max-then-sum over stacking categories in ascending order (0x33fb70), allocation-free; the sum starts at 0.0f.
    return reduce_by_category(
        [&](auto&& f) {
            for (const PlayerEntry& e : player_entries())
                if (e.player == player && e.list == static_cast<uint8_t>(l)) f(e.category, e.value);
        },
        [](float v, float best) { return v > best; }, false);
}

bool ClassHost::target_filter(const SpecialAbilityDesc& s, ObjectId target) const {
    // 0x48e290 -> 0x39f300 (TACTICAL_COMBAT §5.4.1), in order: (1) the type is in Applicable_Unit_Types -> true (the
    // categories and Excluded_Unit_Types are not looked at); (2) Applicable_Unit_Categories misses the CategoryMask ->
    // false, and so does a CategoryMask that meets Excluded_Unit_Categories (+0x88; #699, 0x48e290 passes it as 0x39f300's
    // 4th argument [H]), so an empty categories mask rejects every unlisted type; (3) the type is in Excluded_Unit_Types
    // -> false. No tags at all: nothing passes.
    if (target == kNoObject || !combat().has_unit(target)) return false;
    const combat::UnitDesc& td = combat().data().units[combat().desc_index(target)];
    for (int32_t a : s.applicable_types)
        if (a >= 0 && a == td.object_type) return true;
    if ((s.applicable_categories & td.category_mask) == 0 || (s.excluded_categories & td.category_mask) != 0) return false;
    for (int32_t x : s.excluded_types)
        if (x >= 0 && x == td.object_type) return false;
    return true;
}

bool ClassHost::in_range(const AbilityObject& o, const SpecialAbilityDesc& s, ObjectId target, ObjectId container) const {
    // Target_In_Range (0x48d820, slot 44) and not Must_Close_Range (0x48e100, slot 46), TACTICAL_COMBAT §5.4.2:
    // the weapon range test (TACTICAL_GAPS §3.1) with the ability's ranges swapped in, from the user's position P_U.
    // In range <=> d <= R + E (XY, float, non-strict; d = 0 passes): R = Activation_Max_Range when > 0, else the user's
    // max attack range (with its modifiers); E = the target's footprint half-extent along the line of sight (the
    // LAND_OBSTACLE aim walk: sqrt(200)). The user's own radius is not in it. `container` (Tactical_Bribe apply 0x5b07c0,
    // a land squad container T from the host): in range when T (R + 10, no footprint term) OR the target is; too close
    // only when T AND the target are. A container user passes when any live member does [port].
    // s78n t01 (§5.4.2 slot 44 / step 1, LOB_SOLVER §3.1 / §3.3):
    // - a user whose current weapon is a grenade (Projectile_Category 3): "in range" is the lob solve alone at that
    //   weapon's Max_Speed from P_U to the target itself + its Ranged_Target_Z_Adjust (no R, E, ability range or melee
    //   redirect); for T, to the container position [port: T's own Ranged_Target_Z_Adjust is not added].
    // - melee redirect: a user with Targeting_Max_Attack_Distance <= Melee_Cutoff_Range against a container (X or T)
    //   is tested against the container's live member nearest P_U, in both the max and the min test; no container
    //   member alive: the container itself.
    // s78n t02 (§5.4.4 item 1, slot 46 0x5683a0 in full): too close <=> r > 0 and D <= r + E', r = Activation_Min_Range
    // when > 0 (the override), else the user's Targeting_Min_Attack_Distance. Without the override a team-member target
    // is first retested against the live member of its container nearest P_U (its own position and E'). D = the XY
    // centre distance and E' = CombatSystem::min_range_geometry_of (the X half-extent, or Y when U's unnormalised offset
    // along X's facing is <= 0.7071; LAND_OBSTACLE: E' = 0, no aim walk), not slot 43's E. T's E' is the joint box of its
    // members' slots (squad_joint_half_extents through AbilityHost::land_squad_slots; [port] unset: 0). The nearest-member
    // pick (0x404fc0, also the melee redirect's) is 3-D squared distance, strict <, member list order (ties: the earlier
    // member); [port] dead members are skipped.
    Vec3 tpos{};
    const bool has_t = container != kNoObject && host().land_squad_container && host().land_squad_container(container, tpos);
    const AbilityObject* x = obj(target);
    auto nearest_member = [&](const AbilityObject* c, Vec3 pu) {
        ObjectId best_id = kNoObject;
        if (!c || !c->is_container) return best_id;
        float best = 0.0f;
        for (ObjectId m : c->members) {
            if (!alive_unit(m)) continue;
            const Vec3 pm = combat().position(m);
            const float dx = pm.x - pu.x, dy = pm.y - pu.y, dz = pm.z - pu.z;
            const float dm = (dx * dx + dy * dy) + dz * dz;
            if (best_id == kNoObject || dm < best) {
                best_id = m;
                best = dm;
            }
        }
        return best_id;
    };
    // slot 46 steps 4 - 7 on a unit target (step 1 is the caller's redirect); the caller tests r > 0.
    auto too_close_to = [&](ObjectId xr, Vec3 pu, float r, bool override_set) {
        ObjectId xm = xr;
        if (!override_set) {  // step 4: a team member -> the member of its container nearest P_U
            const AbilityObject* xo = obj(xr);
            const AbilityObject* c = xo && xo->container != kNoObject ? obj(xo->container) : nullptr;
            const ObjectId m = nearest_member(c, pu);
            if (m != kNoObject) xm = m;
        }
        float D = 0.0f, E = 0.0f;
        (void)combat().min_range_geometry_of(xm, pu, D, E);
        return D <= r + E;
    };
    // T's slot-46 term: the joint box half-extent picked by U's unnormalised offset along T's facing (step 6).
    auto container_min_extent = [&](Vec3 pu) {
        if (!host().land_squad_slots) return 0.0f;  // [port] no slot layout: E_T = 0
        std::vector<SquadSlot> slots;
        float jiggle = 0.0f;
        Vec3 f{1.0f, 0.0f, 0.0f};
        if (!host().land_squad_slots(container, slots, jiggle, f)) return 0.0f;
        float hx = 0.0f, hy = 0.0f;
        squad_joint_half_extents(slots, jiggle, hx, hy);
        float fx = f.x, fy = f.y;
        const float f2 = fx * fx + fy * fy;
        if (f2 > 0.0f) {
            const float fi = 1.0f / dmath::sqrt(f2);
            fx = fx * fi;
            fy = fy * fi;
        } else {
            fx = 1.0f;
            fy = 0.0f;
        }
        const float p = fx * (pu.x - tpos.x) + fy * (pu.y - tpos.y);
        return (p < 0.0f ? -p : p) > 0.7071f ? hx : hy;
    };
    auto check = [&](ObjectId u) {
        const Vec3 pu = combat().position(u);
        const float R = s.max_range > 0.0f ? s.max_range : combat().attack_range(u);
        const bool override_set = s.min_range > 0.0f;
        const float r = override_set ? s.min_range : combat().min_attack_distance(u);
        const bool lob = combat().has_grenade_weapon(u);  // s78n t01
        const bool melee = combat().melee_attacker(u);    // s78n t01
        // the melee redirect (step 1) of a container X; X itself otherwise.
        ObjectId xr = target;
        if (melee && x && x->is_container) {
            const ObjectId m = nearest_member(x, pu);
            if (m != kNoObject) xr = m;
        }
        float d = 0.0f, E = 0.0f;
        (void)combat().range_geometry_of(xr, pu, d, E);
        bool in_max = lob ? combat().weapon_lob_reaches(u, pu, combat().target_point(target)) : d <= R + E;
        bool too_close = r > 0.0f && too_close_to(xr, pu, r, override_set);  // s78n t02
        if (has_t) {  // T first: in range of T or of X; too close to T and to X
            const ObjectId tm = melee ? nearest_member(obj(container), pu) : kNoObject;  // melee redirect
            float dm = 0.0f, Em = 0.0f;
            if (tm != kNoObject) (void)combat().range_geometry_of(tm, pu, dm, Em);
            const float dt = combat::distance_xy(pu, tpos);
            const bool t_in = lob                 ? combat().weapon_lob_reaches(u, pu, tpos)
                              : tm != kNoObject ? dm <= R + Em
                                                : dt <= R + 10.0f;
            in_max = t_in || in_max;
            // T (a container, never a member: no step-4 retest) is too close when dt <= r + E_T; with the
            // melee redirect, its nearest member's own test.
            if (too_close)
                too_close = tm != kNoObject ? too_close_to(tm, pu, r, override_set) : dt <= r + container_min_extent(pu);
        }
        return in_max && !too_close;
    };
    if (o.combat_unit) return check(o.id);
    for (ObjectId m : o.members)
        if (alive_unit(m) && check(m)) return true;
    return false;
}

bool ClassHost::range_ok(const AbilityObject& o, const SpecialAbilityDesc& s, ObjectId target, bool with_container) const {
    if (target == kNoObject || target == o.id || !combat().has_unit(target)) return true;
    const AbilityObject* x = with_container ? obj(target) : nullptr;
    return in_range(o, s, target, x ? x->container : kNoObject);
}

float ClassHost::draw_unit() { return rng() ? rng()->inline_unit_float() : 0.0f; }

float ClassHost::draw_float(float lo, float hi) { return rng() ? rng()->range_float(lo, hi) : lo; }

int32_t ClassHost::draw_int(int32_t lo, int32_t hi) { return rng() ? rng()->range_int(lo, hi) : lo; }

void ClassHost::move_order(ObjectId id, Vec3 p, uint32_t frame, uint8_t type) {
    AbilityEvent e;
    e.kind = AbilityEventKind::MoveOrder;
    e.type = type;
    e.id = id;
    e.point = p;
    e.frame = frame;
    event_log().push_back(e);
}

void ClassHost::stop_order(ObjectId id, uint32_t frame, int32_t hold) {
    event(AbilityEventKind::StopOrder, 0, id, kNoObject, frame);
    event_log().back().value = hold;
}

void ClassHost::snap_face(AbilityObject& o, ObjectId target) {
    // S8 t10 (LOB_SOLVER §3.5 "Facing at apply", Grenade_Attack 0x700860 / Remote_Bomb 0x719c90): angles 0x20acd0 from the
    // unit to the target's RAW position (no Ranged_Target_Z_Adjust; roll and pitch 0), snapped at once by 0x3a8710 (no turn
    // rate). Skipped while obj +0x3a0 & 0x10 (weapons disabled / stunned). Not re-faced at the throw, not restored after.
    if (o.weapons_disabled || !host().snap_yaw || target == kNoObject || !combat().has_unit(target)) return;
    const Vec3 a = position(o), b = combat().position(target);
    const float dx = b.x - a.x, dy = b.y - a.y;
    if (dx == 0.0f && dy == 0.0f) return;  // [port] no direction: the facing is kept
    const float yaw = dmath::atan2(dy, dx) * (180.0f / dmath::kPiF);
    host().snap_yaw(o.id, yaw);
    if (o.combat_unit && combat().has_unit(o.id)) {  // the combat facing at once (the host re-pushes it every tick)
        float s = 0.0f, c = 1.0f;
        dmath::sincos(yaw * (dmath::kPiF / 180.0f), s, c);
        combat().set_facing(o.id, Vec3{c, s, 0.0f});
    }
}

void ClassHost::immobilize(AbilityObject& o, int32_t delta, uint32_t frame) {
    // 0x3a8e50 (A1_READINGS §28.8): +1 / -1 clamped at 0.
    const int32_t before = o.immobilize;
    o.immobilize = std::max<int32_t>(0, before + delta);
    if (before == 0 && o.immobilize > 0) event(AbilityEventKind::Immobilised, 0, o.id, kNoObject, frame);
    if (before > 0 && o.immobilize == 0) event(AbilityEventKind::Released, 0, o.id, kNoObject, frame);
}

void ClassHost::lock_pair(AbilityObject& o, uint8_t flag, bool lock, uint32_t frame) {
    // OI follow-up t04 (A1_READINGS §28.9 table): one caller's lock / unlock on the shared counter. [port] the flag keeps
    // each pair balanced (the original's unconditional releases are hidden by the clamp at 0).
    if (lock == ((o.lock_flags & flag) != 0)) return;
    o.lock_flags = static_cast<uint8_t>(lock ? (o.lock_flags | flag) : (o.lock_flags & ~flag));
    immobilize(o, lock ? +1 : -1, frame);
}

bool ClassHost::has(const AbilityObject& o, uint32_t t) const {
    if (t < 1 || t > kMaxAbilityType) return false;
    if (o.is_container && !ability_type_info(t).per_unit) {  // 0x3986b0: any member has it
        for (ObjectId m : o.members)
            if (const AbilityObject* mo = obj(m))
                if (!mo->dead && has(*mo, t)) return true;
        return false;
    }
    return o.record[t] >= 0;
}

bool ClassHost::active_state(const AbilityObject& o, uint32_t t) const {
    // Is_Unit_Ability_Active (0x39b950) [H]
    if (t < 1 || t > kMaxAbilityType) return false;
    const AbilityTypeInfo& in = ability_type_info(t);
    if (o.is_container && !in.per_unit) {
        bool any = false;
        for (ObjectId m : o.members) {
            const AbilityObject* mo = obj(m);
            if (!mo || mo->dead || !has(*mo, t)) continue;
            any = true;
            if (!active_state(*mo, t)) return false;
        }
        return any;
    }
    if (!has(o, t) || !record_of(o, t)) return false;
    if (in.behavior != kBehaviorNone && in.mode == 0) return o.behavior[t] != 0;  // DEPLOY_TROOPERS (HUNT/LURE: M = 1)
    if (t == kDeploy) return o.deployed != 0;                     // OI abilities: the deployed state
    if (t == kBarrage) return o.active[t] != 0 || o.barrage != 0;  // ... or a barrage in progress
    return o.active[t] != 0;  // JET_PACK's locomotor jump query is not modelled (slot byte, never written: M = 0)
}

void ClassHost::start_active(AbilityObject& o, uint32_t t) {
    const UnitAbilityRecord* r = record_of(o, t);
    if (r && desc(o).countdown) o.cd.start_active(t, r->expiration_seconds, config().fps);
}

void ClassHost::sync_combat(const AbilityObject& o) {
    // Mod_Multiplier (system B) reads the first two Unit_Abilities_Data entries where Is_Active. #417: one hand-over of
    // the unit's state when either slot's activity changed.
    if (!o.combat_unit || o.dead) return;
    const AbilityObjectDesc& d = desc(o);
    std::array<uint8_t, 2> act{0, 0};
    bool changed = false;
    for (size_t s = 0; s < 2; ++s) {
        act[s] = combat().ability_active(o.id, static_cast<int>(s)) ? uint8_t{1} : uint8_t{0};
        if (s >= d.unit_abilities.size()) continue;
        const uint8_t on = active_state(o, d.unit_abilities[s].combat.ability_type) ? uint8_t{1} : uint8_t{0};
        changed = changed || on != act[s];
        act[s] = on;
    }
    if (changed) combat().set_ability_state(o.id, combat_ability_state(d, act));
}

void ClassHost::change_owner(AbilityObject& o, int32_t owner, uint32_t frame) {
    // 0x38e5a0 (Hack / Tactical_Bribe / convert): the object and, for a team member, its container.
    auto one = [&](AbilityObject& x) {
        if (x.dead || x.owner == owner) return;
        x.owner = owner;
        if (x.combat_unit) combat().set_owner(x.id, owner);
        AbilityEvent e;
        e.kind = AbilityEventKind::OwnerChanged;
        e.id = x.id;
        e.value = owner;
        e.frame = frame;
        event_log().push_back(e);
    };
    const ObjectId cid = o.container;
    one(o);
    if (cid != kNoObject)
        if (AbilityObject* c = obj(cid)) one(*c);
}

int32_t ClassHost::interval_of(const SpecialAbilityDesc& s) const {
    return s.service_interval >= 0 ? s.service_interval : special_service_interval(s.cls, config().fps);
}

bool ClassHost::applied(const AbilityObject& o, SpecialClass cls) const {
    return std::any_of(o.specials.begin(), o.specials.end(),
                       [&](const SpecialState& sp) { return sp.applied && desc(sp).cls == cls; });
}

bool ClassHost::target_affected(ObjectId target, SpecialClass cls, ObjectId except) const {
    for (const AbilityObject& u : objects()) {
        if (u.id == except || u.dead) continue;
        for (const SpecialState& sp : u.specials)
            if (sp.applied && sp.target == target && desc(sp).cls == cls) return true;
    }
    return false;
}

bool ClassHost::anim_busy(const AbilityObject& o, uint32_t frame) const {
    const int32_t clip = config().mode == GameMode::Land ? anim_before(o, frame).type : -1;
    return std::any_of(o.specials.begin(), o.specials.end(), [&](const SpecialState& sp) {
        const SpecialAbilityDesc& s = desc(sp);
        const ClassRules* rules = class_rules(s.cls);
        return rules && rules->keeps_busy && rules->keeps_busy(*this, s, sp, clip);
    });
}

ClipTiming ClassHost::clip_timing(ObjectId id, int32_t anim_type, std::string_view anim_name,
                                                     uint32_t variant) const {
    ClipTiming t;
    if (anim_type < 0 && anim_name.empty()) return t;
    uint32_t count = 0;
    float fps = 0.0f;
    if (!world().clip(id, anim_type, anim_name, variant, count, fps) || count == 0 || !(fps > 0.0f)) return t;
    t.rate = fps / 30.0f;
    t.count = static_cast<float>(count);
    t.end = count >= 2 ? static_cast<float>(count - 2) : 0.0f;
    return t;
}

// OI follow-up t01 (ABILITIES_HARDPOINTS §4.14 [port]): the owner's primary slot as far as the sim knows it. Only the
// ability system's own plays (and non-overlay weapon shots of melee owners) are recorded; a play without clip data leaves
// the record unchanged, so headless runs without models keep "none" and every gate passes.
int32_t ClassHost::anim_type_of(std::string_view anim_name) const {
    return (host().anim_type && !anim_name.empty()) ? host().anim_type(anim_name) : -1;
}

uint32_t ClassHost::variant_count(ObjectId id, int32_t type) const {
    return type < 0 ? 0 : world().clip_variants(id, type);
}

uint32_t ClassHost::resolve_variant(ObjectId id, int32_t type, uint32_t variant) {
    // r3h t03 (§4.15): index 0xFFFF = one synced Get_Int(0, n - 1) when the model has n >= 2 variants (0x1ffb40 returns at
    // once for one variant; no clip: no draw); an explicit index is kept.
    if (variant != kDrawVariant) return variant;
    const uint32_t n = variant_count(id, type);
    return n >= 2 ? static_cast<uint32_t>(draw_int(0, static_cast<int32_t>(n) - 1)) : 0u;
}

uint32_t ClassHost::play_anim(AbilityObject& o, int32_t type, std::string_view anim_name, uint32_t variant, bool loop, float speed,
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
    clip_plays().push_back(p);
    return variant;
}

bool ClassHost::queue_play(ObjectId id, int32_t type, uint32_t variant, bool loop, float blend, float speed, uint32_t frame,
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
    clip_plays().push_back(p);
    return true;
}

AnimView ClassHost::anim_view(const AbilityObject& o, uint32_t frame) const {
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

}  // namespace alamo::tactical::abilities
