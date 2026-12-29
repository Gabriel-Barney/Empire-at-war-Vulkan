#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"

#include <algorithm>

#include "alamo/core/dmath.hpp"

namespace alamo::tactical::abilities {

using combat::CombatSystem;
using combat::ModList;

namespace {

constexpr int32_t kAnimRevealBegin = 0x69, kAnimRevealLoop = 0x6a, kAnimRevealEnd = 0x6b;  // Force_Sight (§4.14)

}  // namespace

// ================================================================================================
// special abilities (3)
// ================================================================================================

AbilitySystem::SpecialState* AbilitySystem::special_by_crc(Obj& o, uint32_t crc) {
    if (crc == 0) return nullptr;
    for (SpecialState& sp : o.specials)
        if (data_->specials[sp.desc].name_crc == crc) return &sp;
    return nullptr;
}
const AbilitySystem::SpecialState* AbilitySystem::special_by_crc(const Obj& o, uint32_t crc) const {
    if (crc == 0) return nullptr;
    for (const SpecialState& sp : o.specials)
        if (data_->specials[sp.desc].name_crc == crc) return &sp;
    return nullptr;
}

bool AbilitySystem::allowed(const SpecialAbilityDesc& s) const {
    return cfg_.abilities_enabled && style_allowed(s.style, cfg_.mode, cfg_.skirmish);
}

bool AbilitySystem::bm_blocked(int32_t player, bool must_be_bought, uint32_t crc) const {
    // P4 tactical: the campaign Black Market gate (0x39bbd0 / 0x39b0b0); skirmish always passes.
    if (cfg_.skirmish || !must_be_bought || player < 0 || static_cast<size_t>(player) >= bm_blocked_.size()) return false;
    const std::vector<uint32_t>& v = bm_blocked_[static_cast<size_t>(player)];
    return std::binary_search(v.begin(), v.end(), crc);
}

bool AbilitySystem::bm_ok(const Obj& o, uint32_t t) const {
    // P4 tactical: slot t's record (team containers: the first live member's, 0x397d90).
    const UnitAbilityRecord* r = record_of(o, t);
    return !r || !bm_blocked(o.owner, r->must_be_bought_on_black_market, r->gui_name_crc);
}

bool AbilitySystem::enabled(const Obj& o, const SpecialAbilityDesc& s) const {
    if (bm_blocked(o.owner, s.must_be_bought_on_black_market, s.name_crc)) return false;
    for (const TypeOverride& t : type_overrides_)
        if (t.player == o.owner && t.desc == o.desc && t.crc == s.name_crc) return t.enabled != 0;
    return enabled(static_cast<int32_t>(o.owner), s);
}

bool AbilitySystem::enabled(int32_t player, const SpecialAbilityDesc& s) const {
    if (bm_blocked(player, s.must_be_bought_on_black_market, s.name_crc)) return false;  // P4 tactical (0x39b0b0)
    for (const PlayerOverride& p : overrides_)
        if (p.player == player && p.crc == s.name_crc) return p.enabled != 0;
    return s.initially_enabled;
}

bool AbilitySystem::activate_by_name(Obj& o, uint32_t crc, ObjectId target, int32_t hp, uint32_t frame, uint8_t trigger) {
    // SAP_Activate_By_Name (0x37b8a0): allowed in mode, enabled, apply. Nothing while SAP +0x28 is set.
    if (o.sap_disabled) return false;
    SpecialState* sp = special_by_crc(o, crc);
    if (!sp) return false;
    const SpecialAbilityDesc& s = data_->specials[sp->desc];
    if (!allowed(s) || !enabled(o, s)) return false;
    sp->trigger = trigger;
    return apply(o, *sp, target, hp, frame);
}

bool AbilitySystem::target_filter(const SpecialAbilityDesc& s, ObjectId target) const {
    // 0x48e290 -> 0x39f300 (TACTICAL_COMBAT §5.4.1), in order: (1) the type is in Applicable_Unit_Types -> true (the
    // categories and Excluded_Unit_Types are not looked at); (2) Applicable_Unit_Categories misses the CategoryMask ->
    // false, and so does a CategoryMask that meets Excluded_Unit_Categories (+0x88; #699, 0x48e290 passes it as 0x39f300's
    // 4th argument [H]), so an empty categories mask rejects every unlisted type; (3) the type is in Excluded_Unit_Types
    // -> false. No tags at all: nothing passes.
    if (target == kNoObject || !combat_->has_unit(target)) return false;
    const combat::UnitDesc& td = combat_->data().units[combat_->desc_index(target)];
    for (int32_t a : s.applicable_types)
        if (a >= 0 && a == td.object_type) return true;
    if ((s.applicable_categories & td.category_mask) == 0 || (s.excluded_categories & td.category_mask) != 0) return false;
    for (int32_t x : s.excluded_types)
        if (x >= 0 && x == td.object_type) return false;
    return true;
}

bool AbilitySystem::in_range(const Obj& o, const SpecialAbilityDesc& s, ObjectId target, ObjectId container) const {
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
    const bool has_t = container != kNoObject && host_.land_squad_container && host_.land_squad_container(container, tpos);
    const Obj* x = obj(target);
    auto nearest_member = [&](const Obj* c, Vec3 pu) {
        ObjectId best_id = kNoObject;
        if (!c || !c->is_container) return best_id;
        float best = 0.0f;
        for (ObjectId m : c->members) {
            if (!alive_unit(m)) continue;
            const Vec3 pm = combat_->position(m);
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
            const Obj* xo = obj(xr);
            const Obj* c = xo && xo->container != kNoObject ? obj(xo->container) : nullptr;
            const ObjectId m = nearest_member(c, pu);
            if (m != kNoObject) xm = m;
        }
        float D = 0.0f, E = 0.0f;
        (void)combat_->min_range_geometry_of(xm, pu, D, E);
        return D <= r + E;
    };
    // T's slot-46 term: the joint box half-extent picked by U's unnormalised offset along T's facing (step 6).
    auto container_min_extent = [&](Vec3 pu) {
        if (!host_.land_squad_slots) return 0.0f;  // [port] no slot layout: E_T = 0
        std::vector<SquadSlot> slots;
        float jiggle = 0.0f;
        Vec3 f{1.0f, 0.0f, 0.0f};
        if (!host_.land_squad_slots(container, slots, jiggle, f)) return 0.0f;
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
        const Vec3 pu = combat_->position(u);
        const float R = s.max_range > 0.0f ? s.max_range : combat_->attack_range(u);
        const bool override_set = s.min_range > 0.0f;
        const float r = override_set ? s.min_range : combat_->min_attack_distance(u);
        const bool lob = combat_->has_grenade_weapon(u);  // s78n t01
        const bool melee = combat_->melee_attacker(u);    // s78n t01
        // the melee redirect (step 1) of a container X; X itself otherwise.
        ObjectId xr = target;
        if (melee && x && x->is_container) {
            const ObjectId m = nearest_member(x, pu);
            if (m != kNoObject) xr = m;
        }
        float d = 0.0f, E = 0.0f;
        (void)combat_->range_geometry_of(xr, pu, d, E);
        bool in_max = lob ? combat_->weapon_lob_reaches(u, pu, combat_->target_point(target)) : d <= R + E;
        bool too_close = r > 0.0f && too_close_to(xr, pu, r, override_set);  // s78n t02
        if (has_t) {  // T first: in range of T or of X; too close to T and to X
            const ObjectId tm = melee ? nearest_member(obj(container), pu) : kNoObject;  // melee redirect
            float dm = 0.0f, Em = 0.0f;
            if (tm != kNoObject) (void)combat_->range_geometry_of(tm, pu, dm, Em);
            const float dt = combat::distance_xy(pu, tpos);
            const bool t_in = lob                 ? combat_->weapon_lob_reaches(u, pu, tpos)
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

bool AbilitySystem::accepts(const Obj& o, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame) const {
    // vfunc +0x28 per class
    switch (s.cls) {
        case SpecialClass::TractorBeam: {
            if (!alive_unit(target) || !combat_->is_enemy(o.owner, combat_->owner(target))) return false;
            if (!target_filter(s, target)) return false;
            if (!combat_->clash_allows(o.id, target)) return false;  // 0x710540 pairing rule (HERO_CLASH §5.2)
            if (combat_->flags(target) & combat::kUnitLocomotorBusy) return false;
            if (!can(o, kTractorBeam, false, true, frame)) return false;
            if (const Obj* to = obj(target))
                if (to->locomotor_busy || in_nebula_lockout(*to, frame)) return false;
            return true;
        }
        case SpecialClass::IonCannonShot:
        case SpecialClass::LuckyShot:
        case SpecialClass::ConcentrateFire:
        case SpecialClass::EnergyWeapon:
            // the pairing rule (HERO_CLASH §5.2: 0x704a80 / 0x706410 / 0x6eef00 / 0x6f9ca0)
            return alive_unit(target) && combat_->is_enemy(o.owner, combat_->owner(target)) && target_filter(s, target) &&
                   combat_->clash_allows(o.id, target);
        case SpecialClass::Unsupported: return false;
        case SpecialClass::Stealth:
        case SpecialClass::SensorJamming:
        case SpecialClass::LaserDefense:
        case SpecialClass::RedirectBlaster:
        case SpecialClass::AbsorbBlaster:
        case SpecialClass::ForceSight: return true;
        default: return class_accepts(o, s, target, frame);  // OI abilities (ability_classes.cpp)
    }
}

void AbilitySystem::shot_units(Obj& o, std::array<Obj*, 64>& out, uint32_t& n) {
    n = 0;
    if (o.combat_unit) out[n++] = &o;
    for (ObjectId m : o.members) {
        Obj* mo = obj(m);
        if (mo && !mo->dead && n < out.size()) out[n++] = mo;
    }
}

bool AbilitySystem::apply(Obj& o, SpecialState& sp, ObjectId target, int32_t hp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    const uint32_t crc = desc(o).name_crc;
    switch (s.cls) {
        case SpecialClass::TractorBeam: {  // 0x710130 [H]
            if (!alive_unit(target) || !in_range(o, s, target)) return false;
            if (sp.applied) remove_special(o, sp, frame);
            if (!set_active(o, kTractorBeam, true, frame, target)) return false;
            float v = -s.target_speed_decrease;
            const Obj* to = obj(target);
            const combat::UnitDesc& td = combat_->data().units[combat_->desc_index(target)];
            const bool hero = to && desc(*to).hero;
            if ((td.category_mask & cfg_.corvette_category) && !hero) v = v * 2.0f;  // corvettes x2
            combat_->set_unit_modifier(target, ModList::MaxSpeed, s.stacking_category, v, combat::kPermanent, crc, o.id);
            sp.applied = 1;
            sp.target = target;
            sp.hp = -1;
            event(AbilityEventKind::EffectOn, kTractorBeam, o.id, target, frame);
            return true;
        }
        case SpecialClass::IonCannonShot:
        case SpecialClass::LuckyShot: {  // 0x704980 / 0x706320
            const bool ion = s.cls == SpecialClass::IonCannonShot;
            const uint32_t t = ion ? kIonCannonShot : kLuckyShot;
            const size_t k = ion ? 0u : 1u;
            std::array<Obj*, 64> units{};
            uint32_t n = 0;
            shot_units(o, units, n);
            if (o.active[t]) return false;
            for (uint32_t i = 0; i < n; ++i)
                if (units[i]->active[t]) return false;
            if (!alive_unit(target) || !in_range(o, s, target)) return false;
            sp.applied = 1;
            sp.target = target;
            sp.hp = hp;
            sp.fired = 0;
            o.active[t] = 1;
            o.shot_target[k] = target;
            o.shot_hp[k] = hp;
            o.lucky_fired = 0;
            for (uint32_t i = 0; i < n; ++i) {
                Obj& u = *units[i];
                u.active[t] = 1;
                u.shot_target[k] = target;
                u.shot_hp[k] = hp;
                u.shot_proj[k] = -1;
                const UnitAbilityRecord* r = own_record(u, t);
                if (!r) r = record_of(o, t);
                if (r)
                    for (int32_t p : r->projectile_override)
                        if (p >= 0) {
                            u.shot_proj[k] = p;
                            break;
                        }
                u.lucky_fired = 0;
                combat_->reset_weapon_burst(u.id);
                combat_->order_attack(u.id, target, hp);
                sync_combat(u);
            }
            event(AbilityEventKind::EffectOn, static_cast<uint8_t>(t), o.id, target, frame);
            return true;
        }
        case SpecialClass::ConcentrateFire: {  // 0x6f5550
            const UnitAbilityRecord* r37 = record_of(o, kConcentrateFire);
            if (!r37 || !(r37->expiration_seconds > 0.0f) || !desc(o).countdown) return false;
            if (!alive_unit(target) || !in_range(o, s, target)) return false;
            const Vec3 c = position(o);
            const size_t count = combat_->unit_count();
            for (size_t i = 0; i < count; ++i) {  // owner's units within Effective_Radius, ascending id
                const ObjectId u = combat_->unit_id_at(i);
                if (combat_->owner(u) != o.owner || !combat_->can_attack(u)) continue;
                if (const Obj* uo = obj(u))
                    if (active_state(*uo, kHunt)) continue;
                if (combat::distance_xy(c, combat_->position(u)) > r37->effective_radius) continue;
                combat_->order_attack(u, target);  // Attack command (6) executed directly
            }
            if (!set_active(o, kConcentrateFire, true, frame, target)) return false;
            start_active(o, kConcentrateFire);
            combat_->set_unit_modifier(target, ModList::MaxSpeed, s.stacking_category, -s.target_speed_decrease, combat::kPermanent,
                                       crc, o.id);
            sp.applied = 1;
            sp.target = target;
            event(AbilityEventKind::EffectOn, kConcentrateFire, o.id, target, frame);
            return true;
        }
        case SpecialClass::EnergyWeapon: {  // 0x6f9ad0 [M]
            if (!alive_unit(target) || !in_range(o, s, target)) return false;
            if (!set_active(o, kEnergyWeapon, true, frame, target)) return false;
            start_active(o, kEnergyWeapon);
            sp.applied = 1;
            sp.target = target;
            event(AbilityEventKind::EffectOn, kEnergyWeapon, o.id, target, frame);
            return true;
        }
        case SpecialClass::Stealth: {  // 0x5926e0 [H]
            if (!o.combat_unit) return false;
            const uint8_t t = sp.trigger ? sp.trigger : static_cast<uint8_t>(kStealth);
            const UnitAbilityRecord* r = record_of(o, t);
            const float e = r ? r->expiration_seconds : 0.0f;
            // (1 + s), s = the owner player's stealth-duration list +0x268 (OI abilities: the Battlefield_Modifier entries,
            // its only writer, §2.3.11)
            float f = 1.0f + player_reduce(o.owner, static_cast<uint8_t>(PlayerList::StealthDuration));
            if (f <= 0.0f) f = 1.0f;
            o.stealth_frames = trunc_i32(static_cast<float>(cfg_.fps) * f * e);
            o.stealthed = 1;
            o.last_detected = 0;
            combat_->clear_targets(o.id);
            sp.applied = 1;
            sp.target = o.id;
            refresh_stealth_flag(o, frame);
            event(AbilityEventKind::StealthOn, t, o.id, kNoObject, frame);
            return true;
        }
        case SpecialClass::SensorJamming: {  // 0x719000 [H]
            const UnitAbilityRecord* r63 = own_record(o, kSensorJamming);
            sp.frames = r63 ? trunc_i32(static_cast<float>(cfg_.fps) * r63->expiration_seconds)
                            : trunc_i32(static_cast<float>(cfg_.fps) * s.duration_secs);
            sp.applied = 1;
            sp.target = o.id;
            if (o.combat_unit) combat_->add_emitter_entry(o.id);  // OI abilities: Add_Emitter on every apply (§1.7)
            update_emitter(o);
            event(AbilityEventKind::EffectOn, kSensorJamming, o.id, kNoObject, frame);
            return true;
        }
        case SpecialClass::LaserDefense: {  // 0x7161b0 [H]
            start_recharge(o, kLaserDefense);  // "recharge bookkeeping" [M]
            sp.frames = trunc_i32(static_cast<float>(cfg_.fps) * s.defense_duration);
            sp.cooldown = 0;
            sp.applied = 1;
            sp.target = o.id;
            event(AbilityEventKind::EffectOn, kLaserDefense, o.id, kNoObject, frame);
            return true;
        }
        case SpecialClass::RedirectBlaster:
        case SpecialClass::AbsorbBlaster: return false;  // only through the Take_Damage trigger
        default: return class_apply(o, sp, target, hp, frame);  // OI abilities (ability_classes.cpp)
        case SpecialClass::ForceSight: {  // fog follow-up: ForceSightAbilityClass 0x713ba0 (legacy docs/re/FOG_OF_WAR.md §3.3)
            // While channelling (Force_Sight_Duration_In_Secs [M]): Reveal_All for the owner; the recharge starts at
            // activation [port].
            {  // §4.14 gates: busy -> refused; Force_Revel_Begin / Loop -> already running; Force_Revel_End -> refused
                const AnimView v = anim_before(o, frame);
                if (anim_busy(o, frame) || v.type == kAnimRevealEnd) return false;
                if (v.type == kAnimRevealBegin || v.type == kAnimRevealLoop) return true;
            }
            if (sp.applied) return false;
            // OI abilities: the apply stops the unit (animation 0x69, §2.3.10); Force Reveal begin 0x713a90 is a
            // stop-and-hold 0x3a9880 (MOVEMENT §4.7.2): one ctor draw.
            stop_order(o.id, frame, kStopHold);
            play_anim(o, kAnimRevealBegin, {}, kDrawVariant, false, 1.0f, kAnimHoldLoop, frame);  // §4.14: Begin, then the Loop
            sp.frames = trunc_i32(static_cast<float>(cfg_.fps) * s.force_sight_duration);
            sp.applied = 1;
            sp.target = o.id;
            sp.player = o.owner;
            start_recharge(o, sp.trigger ? sp.trigger : static_cast<uint8_t>(kForceSight));
            if (host_.fog_reveal_all && sp.player >= 0) host_.fog_reveal_all(sp.player, true);
            event(AbilityEventKind::EffectOn, kForceSight, o.id, kNoObject, frame);
            return true;
        }
        case SpecialClass::Unsupported: return false;
    }
}

void AbilitySystem::remove_special(Obj& o, SpecialState& sp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    const uint32_t crc = desc(o).name_crc;
    const ObjectId target = sp.target;
    sp.applied = 0;
    switch (s.cls) {
        case SpecialClass::TractorBeam:  // 0x710880
            set_active(o, kTractorBeam, false, frame, kNoObject);
            combat_->remove_unit_modifiers_in_list(target, ModList::MaxSpeed, o.id, crc);
            if (Obj* to = obj(target)) to->tractored = 0;
            deactivate_early(o, kTractorBeam, frame);
            break;
        case SpecialClass::IonCannonShot:
        case SpecialClass::LuckyShot: {  // 0x705250 / 0x7069e0
            const bool ion = s.cls == SpecialClass::IonCannonShot;
            const uint32_t t = ion ? kIonCannonShot : kLuckyShot;
            const size_t k = ion ? 0u : 1u;
            std::array<Obj*, 64> units{};
            uint32_t n = 0;
            shot_units(o, units, n);
            bool fired = o.lucky_fired != 0;
            uint32_t still = 0, members = 0;  // OI abilities: k members still active of n (0x705250)
            for (uint32_t i = 0; i < n; ++i)
                if (units[i] != &o) {
                    ++members;
                    if (units[i]->active[t]) ++still;
                }
            for (uint32_t i = 0; i < n; ++i) {
                Obj& u = *units[i];
                fired = fired || u.lucky_fired;
                u.active[t] = 0;
                u.shot_target[k] = kNoObject;
                u.shot_hp[k] = -1;
                u.shot_proj[k] = -1;
                sync_combat(u);
            }
            o.active[t] = 0;
            o.shot_target[k] = kNoObject;
            o.shot_hp[k] = -1;
            // Recharge (TACTICAL_GAPS §1.11 [H]): ion -> only a team-container owner with some member that fired (k < n);
            // a non-team owner never recharges on this path. Lucky -> only if the shot fired.
            if (ion ? (o.is_container && still < members) : fired) start_recharge(o, t);
            o.lucky_fired = 0;
            break;
        }
        case SpecialClass::ConcentrateFire:  // 0x6f5d50
            if (active_state(o, kConcentrateFire)) set_active(o, kConcentrateFire, false, frame, kNoObject);
            combat_->remove_unit_modifiers_in_list(target, ModList::MaxSpeed, o.id, crc);
            break;
        case SpecialClass::EnergyWeapon:
            if (active_state(o, kEnergyWeapon)) {
                set_active(o, kEnergyWeapon, false, frame, kNoObject);
                deactivate_early(o, kEnergyWeapon, frame);
            }
            break;
        case SpecialClass::Stealth:
            if (o.stealthed) break_stealth(o, frame);
            break;
        case SpecialClass::SensorJamming:
            sp.frames = 0;
            update_emitter(o);
            break;
        case SpecialClass::LaserDefense:
            sp.frames = 0;
            break;
        case SpecialClass::ForceSight:  // fog follow-up: 0x713d20 Undo Reveal_All for the player it was applied for
            if (host_.fog_reveal_all && sp.player >= 0) host_.fog_reveal_all(sp.player, false);
            sp.player = -1;
            sp.frames = 0;
            play_anim(o, kAnimRevealEnd, {}, kDrawVariant, false, 1.0f, kAnimIdleService, frame, 0.5f);  // §4.14: End, then IDLE
            break;
        default: class_remove(o, sp, frame); break;  // OI abilities
    }
    sp.target = kNoObject;
    sp.hp = -1;
    event(AbilityEventKind::Ended, sp.trigger, o.id, target, frame);
}

void AbilitySystem::update_special(Obj& o, SpecialState& sp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    switch (s.cls) {
        case SpecialClass::TractorBeam: {  // 0x710710
            const bool keep = active_state(o, kTractorBeam) && can(o, kTractorBeam, false, true, frame) &&
                              alive_unit(sp.target) && in_range(o, s, sp.target) &&
                              !(obj(sp.target) && in_nebula_lockout(*obj(sp.target), frame));
            if (!keep) {
                remove_special(o, sp, frame);
                return;
            }
            if (Obj* to = obj(sp.target)) to->tractored = 1;
            return;
        }
        case SpecialClass::IonCannonShot:
        case SpecialClass::LuckyShot: {  // 0x704f50 / 0x706850
            const bool ion = s.cls == SpecialClass::IonCannonShot;
            const uint32_t t = ion ? kIonCannonShot : kLuckyShot;
            if (!alive_unit(sp.target) || (obj(sp.target) && in_nebula_lockout(*obj(sp.target), frame))) {
                remove_special(o, sp, frame);
                return;
            }
            std::array<Obj*, 64> units{};
            uint32_t n = 0;
            shot_units(o, units, n);
            bool any = false;
            for (uint32_t i = 0; i < n; ++i)
                if (units[i]->active[t] && can(*units[i], t, false, true, frame)) any = true;
            if (!any) {
                remove_special(o, sp, frame);
                return;
            }
            const size_t k = ion ? 0u : 1u;
            if (sp.hp >= 0 && !combat_->hardpoint_targetable(sp.target, static_cast<uint32_t>(sp.hp))) {
                sp.hp = -1;  // chosen hardpoint died / untargetable
                o.shot_hp[k] = -1;
                for (uint32_t i = 0; i < n; ++i) units[i]->shot_hp[k] = -1;
            }
            for (uint32_t i = 0; i < n; ++i) {
                Obj& u = *units[i];
                if (!u.active[t]) continue;
                if (combat_->current_target(u.id) != sp.target || combat_->ordered_hardpoint(u.id) != sp.hp)
                    combat_->order_attack(u.id, sp.target, sp.hp);
            }
            return;
        }
        case SpecialClass::ConcentrateFire:  // 0x6f5cc0
            if (!active_state(o, kConcentrateFire)) remove_special(o, sp, frame);
            return;
        case SpecialClass::EnergyWeapon: {  // 0x6f9e60 [M]
            const bool keep = active_state(o, kEnergyWeapon) && can(o, kEnergyWeapon, false, true, frame) &&
                              alive_unit(sp.target) && in_range(o, s, sp.target) &&
                              !(obj(sp.target) && in_nebula_lockout(*obj(sp.target), frame));
            if (!keep) {
                remove_special(o, sp, frame);
                return;
            }
            combat::DamageRequest r;
            r.victim = sp.target;
            r.amount = s.damage_per_frame;
            r.kind = combat::kKindNormal;
            r.source = o.id;
            r.hardpoint = combat_->choose_target_hardpoint(o.id, sp.target);
            combat_->take_damage(r, frame);
            return;
        }
        case SpecialClass::Stealth:  // 0x592e80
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
        case SpecialClass::SensorJamming: {  // 0x719620
            if (s.style == ActivationStyle::CombatAutomatic) sp.frames = 10;
            if (in_nebula_lockout(o, frame)) {
                remove_special(o, sp, frame);
                return;
            }
            float r = combat_->data().units[combat_->desc_index(o.id)].passive_missile_shield_radius;
            if (const UnitAbilityRecord* r63 = own_record(o, kSensorJamming)) r = r63->effective_radius;
            if (o.combat_unit) combat_->apply_jamming(o.owner, position(o), r, frame);
            sp.frames = dec_wrap(sp.frames);
            if (sp.frames <= 0) remove_special(o, sp, frame);
            return;
        }
        case SpecialClass::LaserDefense: {  // 0x716730
            if (sp.cooldown <= 0) {
                // 0x716230: first enemy projectile of a targeted category that flew far enough and is
                // within Protection_Radius (3D) is destroyed; serial order (= creation order).
                const Vec3 c = position(o);
                const size_t np = combat_->projectile_count();
                for (size_t i = 0; i < np; ++i) {
                    const combat::ProjectileView v = combat_->projectile(i);
                    if (!v.alive || !combat_->is_enemy(o.owner, v.owner)) continue;
                    if (!(s.targeted_categories & (1u << static_cast<uint32_t>(v.category)))) continue;
                    if (!(v.travelled > s.dist_travelled)) continue;
                    if (combat::distance3(v.pos, c) > s.protection_radius) continue;
                    combat_->detonate_projectile(i, frame);
                    event(AbilityEventKind::Zap, kLaserDefense, o.id, v.shooter, frame);
                    break;
                }
                sp.cooldown = trunc_i32(static_cast<float>(cfg_.fps) * s.zap_recharge);
            } else {
                sp.cooldown = dec_wrap(sp.cooldown);
            }
            sp.frames = dec_wrap(sp.frames);
            if (sp.frames <= 0) remove_special(o, sp, frame);
            return;
        }
        case SpecialClass::ForceSight:  // fog follow-up: channelling countdown
            sp.frames = dec_wrap(sp.frames);
            if (sp.frames <= 0) remove_special(o, sp, frame);
            return;
        default: class_update(o, sp, frame); return;  // OI abilities
    }
}

void AbilitySystem::sap_update(Obj& o, uint32_t frame) {
    // 0x37da80: Abilities in list order; due ones updated, then rescheduled. Nothing while SAP +0x28 is set.
    if (o.sap_disabled) return;
    for (SpecialState& sp : o.specials) {
        if (o.dead) return;
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (interval_of(s) <= 0 || !enabled(o, s)) continue;
        if (sp.due > frame) continue;
        if (sp.applied) update_special(o, sp, frame);
        sp.due = frame + static_cast<uint32_t>(interval_of(s));
    }
}

void AbilitySystem::try_pending(Obj& o, uint32_t frame) {
    // Targeting_Try_Pending_Ability (0x565de0): retried every targeting service until it applies.
    if (o.pending_type < 0 || o.dead) return;
    if (!alive_unit(o.pending_target)) {  // [port] target gone: the order is finished
        o.pending_type = -1;
        o.pending_target = kNoObject;
        return;
    }
    direct_ctx_ = o.pending_direct;  // OI abilities: autofire-issued pendings run the auto-use pre-checks
    const bool fired = activate_by_name(o, o.pending_crc, o.pending_target, o.pending_hp, frame, static_cast<uint8_t>(o.pending_type));
    direct_ctx_ = 1;
    if (fired) {
        event(AbilityEventKind::PendingFired, static_cast<uint8_t>(o.pending_type), o.id, o.pending_target, frame);
        o.pending_type = -1;
        o.pending_target = kNoObject;
        o.pending_hp = -1;
        o.pending_crc = 0;
    }
}

void AbilitySystem::apply_automatic(Obj& o, uint32_t frame) {
    // Automatic styles on unit add (3.1 event triggers) [M]; target = self. None while SAP +0x28 is set.
    if (o.sap_disabled) return;
    for (SpecialState& sp : o.specials) {
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (!style_automatic(s.style) || !allowed(s) || !enabled(o, s)) continue;
        switch (s.cls) {
            case SpecialClass::SensorJamming:
            case SpecialClass::Stealth:
            case SpecialClass::LaserDefense:
            // OI abilities: the event-driven classes (auras, TACTICAL_COMBAT §5.4) and the always-on Force_Healing
            case SpecialClass::CombatBonus:
            case SpecialClass::EnhanceDefense:
            case SpecialClass::BattlefieldModifier:
            case SpecialClass::BasePower:
            case SpecialClass::Weatherproof:
            case SpecialClass::RetreatPrevention:
            case SpecialClass::EnableAbility:
            case SpecialClass::GarrisonUpgrade:  // Ground_ / Space_Automatic on the upgrade object
            case SpecialClass::WeaponSwap:  // OI abilities: Permanent_Weapon_Swap (Ground_Automatic) [port: at unit add]
            case SpecialClass::StarbaseUpgrade:  // Skirmish_Automatic on the built upgrade object (HARDPOINT_DISABLED §3)
            case SpecialClass::FindWeakness:     // #1343: Space_Automatic (Thrawn / Dodonna)
            case SpecialClass::ForceHealing: apply(o, sp, o.id, -1, frame); break;
            default: break;
        }
    }
}

// ================================================================================================
// stealth (3.7)
// ================================================================================================

bool AbilitySystem::stealthed_now(const Obj& o, uint32_t frame) const {
    if (!o.stealthed) return false;
    const auto d = static_cast<uint32_t>(trunc_i32(static_cast<float>(cfg_.fps) * cfg_.stealth_detection_time));
    return o.last_detected + d < frame;
}

void AbilitySystem::refresh_stealth_flag(const Obj& o, uint32_t frame) {
    if (o.combat_unit && !o.dead) combat_->set_flag(o.id, combat::kUnitStealthed, stealthed_now(o, frame));
}

void AbilitySystem::break_stealth(Obj& o, uint32_t frame) {
    // 0x592d00
    o.stealth_frames = 0;
    o.stealthed = 0;
    for (SpecialState& sp : o.specials)
        if (sp.applied && data_->specials[sp.desc].cls == SpecialClass::Stealth) {
            sp.applied = 0;
            sp.target = kNoObject;
        }
    refresh_stealth_flag(o, frame);
    event(AbilityEventKind::StealthBroken, kStealth, o.id, kNoObject, frame);
}

void AbilitySystem::detect(Obj& o, uint32_t frame) {
    // 0x592ae0: the first live enemy (ascending id) within 3D distance < its detection range. #67 t02: Is_Stealthed is
    // read before the scan; stealthed before and not after -> the reveal (SFX_Stealth_Reveal, presentation).
    const bool was_stealthed = stealthed_now(o, frame);
    const Vec3 p = position(o);
    const size_t count = combat_->unit_count();
    for (size_t i = 0; i < count; ++i) {
        const ObjectId u = combat_->unit_id_at(i);
        if (!alive_unit(u) || !combat_->is_enemy(o.owner, combat_->owner(u))) continue;
        const Obj* uo = obj(u);
        const float range = uo ? desc(*uo).stealth_detection_range : 0.0f;
        if (!(range > 0.0f)) continue;
        if (combat::distance3(combat_->position(u), p) < range) {
            if (o.last_detected != frame) event(AbilityEventKind::StealthDetected, kStealth, o.id, u, frame);
            o.last_detected = frame;
            if (was_stealthed && !stealthed_now(o, frame)) event(AbilityEventKind::StealthRevealed, kStealth, o.id, u, frame);
            return;
        }
    }
}

}  // namespace alamo::tactical::abilities
