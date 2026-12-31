#include "alamo/tactical/abilities/ability_display.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"

#include <algorithm>

#include "alamo/core/dmath.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "class_rules.hpp"
#include "classes/blast.hpp"
#include "classes/flame_thrower.hpp"
#include "classes/saber_throw.hpp"
#include "classes/sensor_jamming.hpp"
#include "classes/stealth.hpp"

namespace alamo::tactical::abilities {

// ================================================================================================
// public API
// ================================================================================================

ObjectId AbilitySystem::container_of(ObjectId member) const {
    const Obj* o = obj(member);
    return (o && o->container != kNoObject && obj(o->container)) ? o->container : kNoObject;  // removed team: none
}
std::span<const ObjectId> AbilitySystem::members_of(ObjectId container) const {
    const Obj* o = obj(container);
    if (!o || !o->is_container) return {};
    return o->members;
}

bool AbilitySystem::has_ability(ObjectId id, uint8_t type) const {
    const Obj* o = obj(id);
    return o && has(*o, type);
}
void AbilitySystem::active_ability_bits(ObjectId id, uint64_t (&bits)[2]) const {
    const Obj* o = obj(id);
    if (!o) return;
    // Ordinary units can only activate their own XML slots. Containers also
    // forward types absent from their own descriptor to squad members.
    const auto collect = [&](uint32_t t) {
        if (t < 128 && active_state(*o, t)) bits[t / 64] |= uint64_t{1} << (t % 64);
    };
    if (o->is_container) {
        for (uint32_t t = 1; t <= kMaxAbilityType; ++t) collect(t);
    } else {
        for (const auto& record : desc(*o).unit_abilities) collect(record.type);
    }
}
bool AbilitySystem::is_active(ObjectId id, uint8_t type) const {
    const Obj* o = obj(id);
    return o && active_state(*o, type);
}
bool AbilitySystem::saber_params(ObjectId id, int32_t& projectile, float& catch_dist) const {
    const Obj* o = obj(id);
    if (!o) return false;
    for (const SpecialState& sp : o->specials) {
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (s.cls != SpecialClass::SaberThrow) continue;
        projectile = s.projectile;
        catch_dist = class_fields<SaberThrowFields>(s).catch_dist;
        return true;
    }
    return false;
}
bool AbilitySystem::can_activate(ObjectId id, uint8_t type, bool check_recharge, bool check_nebula, uint32_t frame) const {
    const Obj* o = obj(id);
    return o && can(*o, type, check_recharge, check_nebula, frame) && bm_ok(*o, type);  // P4 tactical: BM gate
}
void AbilitySystem::object_ids(std::vector<ObjectId>& out) const {
    out.clear();
    out.reserve(objs_.size());
    for (const Obj& o : objs_) out.push_back(o.id);
}
void AbilitySystem::lane_types(ObjectId id, uint32_t frame, std::vector<std::pair<uint8_t, uint8_t>>& out) const {
    out.clear();
    const Obj* o = obj(id);
    if (!o) return;
    // Candidates (a superset of the listed types): the object's own slots and autofire bytes, a team's members' slots (a
    // member that is itself a container: every type).
    std::array<uint8_t, kAbilitySlots> cand{};
    for (uint32_t t = 1; t < kAbilitySlots; ++t) cand[t] = (o->record[t] >= 0 || o->autofire[t] != 0) ? 1 : 0;
    if (o->is_container)
        for (const ObjectId m : o->members)
            if (const Obj* mo = obj(m))
                for (uint32_t t = 1; t < kAbilitySlots; ++t) cand[t] |= (mo->is_container || mo->record[t] >= 0) ? 1 : 0;
    for (uint32_t t = 1; t < kAbilitySlots; ++t) {
        if (!cand[t]) continue;
        const bool h = has(*o, t);
        if (!h && o->autofire[t] == 0) continue;
        const bool bm = bm_ok(*o, t);
        const bool can_on = can(*o, t, true, true, frame) && bm;  // can_activate(t, true, true)
        const bool active = active_state(*o, t);
        uint8_t b = 0;
        if (h) b |= kLaneHas;
        if (h && bm && (can_on || o->pending_type == static_cast<int32_t>(t))) b |= kLaneReady;  // is_ready
        if (can_on) b |= kLaneCan;
        if (active) b |= kLaneActive;
        if (o->autofire[t] != 0) b |= kLaneAutofire;
        // set_unit_ability_mode gates 1-3: on - can + BM, not active, a zero counter; off - can(false, false), active
        if (can_on && !active && !(desc(*o).countdown && !o->cd.counter_zero(t))) b |= kLaneModeOn;
        if (active && can(*o, t, false, false, frame)) b |= kLaneModeOff;
        // targeted_ability's per-user checks without the target's (alive_unit, accepts)
        if (can_on && !o->dead && o->container == kNoObject) {
            const UnitAbilityRecord* r = record_of(*o, t);
            const SpecialState* sp = r ? special_by_crc(*o, r->gui_name_crc) : nullptr;
            if (sp && allowed(data_->specials[sp->desc]) && enabled(*o, data_->specials[sp->desc])) b |= kLaneTargeted;
        }
        out.emplace_back(static_cast<uint8_t>(t), b);
    }
}
bool AbilitySystem::is_ready(ObjectId id, uint8_t type, uint32_t frame) const {
    const Obj* o = obj(id);
    if (!o || !has(*o, type)) return false;
    if (!bm_ok(*o, type)) return false;  // P4 tactical: BM gate (Lua Is_Ability_Ready 0x57b580)
    return can(*o, type, true, true, frame) || o->pending_type == type;
}
bool AbilitySystem::black_market_allows(ObjectId id, uint8_t type) const {
    const Obj* o = obj(id);
    return !o || bm_ok(*o, type);
}
bool AbilitySystem::is_autofire(ObjectId id, uint8_t type) const {
    const Obj* o = obj(id);
    return o && type < kAbilitySlots && o->autofire[type] != 0;
}
const UnitAbilityRecord* AbilitySystem::record(ObjectId id, uint8_t type) const {
    const Obj* o = obj(id);
    return o ? record_of(*o, type) : nullptr;
}
int32_t AbilitySystem::countdown_counter(ObjectId id, uint8_t type) const {
    const Obj* o = obj(id);
    return (o && type < kAbilitySlots) ? o->cd.counter[type] : 0;
}
int32_t AbilitySystem::countdown_maximum(ObjectId id, uint8_t type) const {
    const Obj* o = obj(id);
    return (o && type < kAbilitySlots) ? o->cd.maximum[type] : 0;
}
uint8_t AbilitySystem::countdown_phase(ObjectId id, uint8_t type) const {
    const Obj* o = obj(id);
    return (o && type < kAbilitySlots) ? o->cd.phase[type] : uint8_t{0};
}
int32_t AbilitySystem::troopers_deployed(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? o->troopers_deployed : 0;
}
std::span<const ObjectId> AbilitySystem::troopers(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? std::span<const ObjectId>(o->troopers) : std::span<const ObjectId>();
}
int32_t AbilitySystem::blast_counter(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? abilities::blast_counter(*this, *o) : 0;
}
float AbilitySystem::speed_override(ObjectId id) const {
    const Obj* o = obj(id);
    if (!o || o->dead) return -1.0f;
    for (const SpecialState& sp : o->specials)
        if (const ClassRules* rules = class_rules(desc(sp).cls); sp.applied && rules && rules->speed) return rules->speed(desc(sp));
    return -1.0f;
}
int32_t AbilitySystem::pending_type(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? o->pending_type : -1;
}
ObjectId AbilitySystem::pending_target(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? o->pending_target : kNoObject;
}
bool AbilitySystem::pending_ranges(ObjectId id, float& min_range, float& max_range) const {
    min_range = max_range = 0.0f;
    const Obj* o = obj(id);
    if (!o || o->pending_type < 0 || o->pending_crc == 0) return false;
    for (const SpecialState& sp : o->specials) {
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (s.name_crc != o->pending_crc) continue;
        min_range = s.min_range;
        max_range = s.max_range;
        return true;
    }
    return false;
}
bool AbilitySystem::is_stealthed(ObjectId id, uint32_t frame) const {
    const Obj* o = obj(id);
    return o && stealthed_now(*this, *o, frame);
}
bool AbilitySystem::bribed(ObjectId id) const {
    const Obj* o = obj(id);
    if (!o) return false;
    if (o->bribed) return true;
    const Obj* c = o->container != kNoObject ? obj(o->container) : nullptr;
    return c && c->bribed;
}
void AbilitySystem::weakness_marks(std::vector<ObjectId>& out) const {
    out.clear();
    for (const Obj& o : objs_)
        if (!o.dead)
            for (const SpecialState& sp : o.specials)
                if (data_->specials[sp.desc].cls == SpecialClass::FindWeakness && sp.target != kNoObject && alive_unit(sp.target))
                    out.push_back(sp.target);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}
bool AbilitySystem::tractored(ObjectId id) const {
    const Obj* o = obj(id);
    return o && o->tractored;
}
bool AbilitySystem::interdicting(ObjectId id) const {
    const Obj* o = obj(id);
    return o && o->interdicting;
}
bool AbilitySystem::interdicted(int32_t player) const {
    for (const SourceEntry& e : source_entries_)  // OI abilities: the player's interdict list (+0x180)
        if (e.player == player && e.kind == kSourceInterdict) return true;
    return false;
}
int32_t AbilitySystem::immobilize_count(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? o->immobilize : 0;
}
int32_t AbilitySystem::anim_type_at(ObjectId id, uint32_t frame) const {
    const Obj* o = obj(id);
    return o ? anim_view(*o, frame).type : -1;
}
float AbilitySystem::anim_clip_frame(ObjectId id, uint32_t frame) const {
    const Obj* o = obj(id);
    if (!o || o->anim_type < 0) return -1.0f;
    return frame > o->anim_start ? static_cast<float>(frame - o->anim_start) * o->anim_rate : 0.0f;
}
std::string_view AbilitySystem::spent_flame_emitter(ObjectId id) const {
    const Obj* o = obj(id);
    return o && !o->dead ? abilities::spent_flame_emitter(*this, *o) : std::string_view{};
}
bool AbilitySystem::lock_movement(ObjectId id, bool lock, uint32_t frame) {
    Obj* o = obj(id);
    if (!o) return false;
    immobilize(*o, lock ? +1 : -1, frame);
    return true;
}
bool AbilitySystem::special_applied(ObjectId id, uint32_t crc) const {
    const Obj* o = obj(id);
    if (!o) return false;
    for (const SpecialState& sp : o->specials)
        if (data_->specials[sp.desc].name_crc == crc) return sp.applied != 0;
    return false;
}
ObjectId AbilitySystem::special_target(ObjectId id, uint32_t crc) const {
    const Obj* o = obj(id);
    if (!o) return kNoObject;
    for (const SpecialState& sp : o->specials)
        if (data_->specials[sp.desc].name_crc == crc) return sp.target;
    return kNoObject;
}
// R5 jamming visual: presentation-only const read (no state, hash or RNG involved).
const SpecialAbilityDesc* AbilitySystem::jamming_special(ObjectId id, float& radius) const {
    const Obj* o = obj(id);
    if (!o || o->dead) return nullptr;
    const SpecialState* sp = applied_jamming(*this, *o);
    if (!sp) return nullptr;
    radius = jamming_radius(*this, *o);
    return &desc(*sp);
}

// presentation-only reads and the visual record (no state the sim reads, hashes or saves).
void AbilitySystem::applied_specials(ObjectId id, std::vector<AppliedSpecialView>& out) const {
    out.clear();
    const Obj* o = obj(id);
    if (!o || o->dead) return;
    for (const SpecialState& sp : o->specials)
        // #728: a Force_Lightning cast is never marked applied (its update is visuals only); its last victim list is
        // listed so the renderer can draw the bolts while FL_Attack plays (0x6fdc40 draws while the list +0x1c8 holds).
        if (sp.applied || (data_->specials[sp.desc].cls == SpecialClass::ForceLightning && !sp.victims.empty()))
            out.push_back({sp.desc, sp.target, sp.victims, sp.phase, static_cast<uint32_t>(sp.counter)});
}
const SpecialAbilityDesc* AbilitySystem::special_desc(uint32_t index) const {
    return index < data_->specials.size() ? &data_->specials[index] : nullptr;
}
float AbilitySystem::get_hull(ObjectId id) const { return combat_->script_hull(id); }
float AbilitySystem::get_shield(ObjectId id) const { return combat_->shield_fraction(id); }
ObjectId AbilitySystem::special_actor(ObjectId id, uint32_t special) const {
    const Obj* o = obj(id);
    if (!o || special >= data_->specials.size()) return kNoObject;
    const SpecialAbilityDesc& s = data_->specials[special];
    const ClassRules* rules = class_rules(s.cls);
    return rules && rules->actor ? rules->actor(*this, *o, s) : id;
}
void AbilitySystem::visual(AbilityVisualKind k, uint32_t frame, ObjectId owner, ObjectId target, uint32_t special) {
    if (!visuals_.empty() && visuals_.front().frame + kVisualKeepFrames < frame)
        std::erase_if(visuals_, [frame](const AbilityVisualEvent& v) { return v.frame + kVisualKeepFrames < frame; });
    visuals_.push_back({k, frame, owner, target, special, ++visual_serial_});
}

uint32_t AbilitySystem::set_unit_ability_mode(std::span<const ObjectId> objects, uint8_t type, bool on, uint32_t frame,
                                              ObjectId target) {
    uint32_t n = 0;
    for (ObjectId id : objects) {
        Obj* o = obj(id);
        if (!o) continue;
        if (!can(*o, type, on, on, frame)) continue;                              // 1
        if (on && !bm_ok(*o, type)) continue;  // P4 tactical: BM gate (GUI / Lua Activate_Ability check it first)
        if (active_state(*o, type) == on) continue;                               // 2
        if (on && desc(*o).countdown && !o->cd.counter_zero(type)) continue;      // 3
        if (set_active(*o, type, on, frame, target)) ++n;                         // 4
    }
    return n;
}

uint32_t AbilitySystem::targeted_ability(std::span<const ObjectId> users, uint8_t type, ObjectId target, int32_t hardpoint,
                                         uint32_t frame) {
    if (type < 1 || type > kMaxAbilityType + 1) return 0;
    if (!alive_unit(target)) return 0;  // target must exist and not be dying
    uint32_t n = 0;
    for (ObjectId id : users) {
        Obj* o = obj(id);
        if (!o || o->dead || o->container != kNoObject) continue;  // squad members are skipped
        if (!can(*o, type, true, true, frame)) continue;
        if (!bm_ok(*o, type)) continue;  // P4 tactical: BM gate
        const UnitAbilityRecord* r = record_of(*o, type);
        if (!r) continue;
        SpecialState* sp = special_by_crc(*o, r->gui_name_crc);
        if (!sp) continue;
        const SpecialAbilityDesc& s = data_->specials[sp->desc];
        if (!allowed(s) || !enabled(*o, s) || !accepts(*o, s, target, frame)) continue;
        // Issue_Auto_Target (0x38d730): attack order + pending ability.
        o->pending_target = target;
        o->pending_hp = hardpoint;
        o->pending_crc = r->gui_name_crc;
        o->pending_type = type;
        o->pending_direct = 1;  // OI abilities: a player / Lua order (pending context flag)
        if (o->combat_unit) combat_->order_attack(o->id, target, hardpoint);
        for (ObjectId m : o->members)
            if (alive_unit(m)) combat_->order_attack(m, target, hardpoint);
        event(AbilityEventKind::TargetIssued, type, o->id, target, frame);
        ++n;
    }
    return n;
}

float AbilitySystem::targeting_bribe_cost(std::span<const ObjectId> users, uint8_t type, ObjectId target,
                                          uint32_t frame) const {
    if (type < 1 || type > kMaxAbilityType + 1 || !alive_unit(target)) return -1.0f;
    for (ObjectId id : users) {
        const Obj* o = obj(id);
        if (!o || o->dead || o->container != kNoObject) continue;
        if (!can(*o, type, true, true, frame) || !bm_ok(*o, type)) continue;
        const UnitAbilityRecord* r = record_of(*o, type);
        const SpecialState* sp = r ? special_by_crc(*o, r->gui_name_crc) : nullptr;
        if (!sp) continue;
        const SpecialAbilityDesc& s = data_->specials[sp->desc];
        const ClassRules* rules = class_rules(s.cls);
        if (!rules || !rules->credits) continue;
        if (!allowed(s) || !enabled(*o, s) || !accepts(*o, s, target, frame)) continue;
        return rules->credits(*this, *o, target);
    }
    return -1.0f;
}

void AbilitySystem::set_autofire(std::span<const ObjectId> objects, uint8_t type, bool on) {
    // Command 58 (0x4b3860) on listed non-member objects that have it, through the setter 0x3a78b0 (OI abilities: slot
    // byte + map entry, Supports_Autofire gate).
    if (type >= kAbilitySlots) return;
    for (ObjectId id : objects) {
        Obj* o = obj(id);
        if (o && o->container == kNoObject && has(*o, type)) set_ability_autofire(id, type, on);
    }
}

bool AbilitySystem::set_unit_ability_active(ObjectId id, uint8_t type, bool on, uint32_t frame, ObjectId target) {
    Obj* o = obj(id);
    return o && set_active(*o, type, on, frame, target);
}

bool AbilitySystem::force_recharge(ObjectId id, uint8_t type, float seconds) {
    Obj* o = obj(id);
    if (!o || type >= kAbilitySlots) return false;
    if (seconds < 0.0f) {
        start_recharge(*o, type);
    } else {
        o->cd.set_duration(type, seconds, cfg_.fps);  // phase unchanged
    }
    return true;
}

bool AbilitySystem::reset_counter(ObjectId id, uint8_t type) {
    Obj* o = obj(id);
    if (!o || type >= kAbilitySlots || o->cd.counter_zero(type)) return false;
    o->cd.counter[type] = 1;
    o->cd.maximum[type] = 1;
    return true;
}

void AbilitySystem::reset_counters(ObjectId id) {
    for (uint32_t t = 1; t < kAbilitySlots; ++t) reset_counter(id, static_cast<uint8_t>(t));
}

void AbilitySystem::set_nebula(ObjectId id, uint32_t frame) {
    if (Obj* o = obj(id)) o->nebula_frame = frame;
}
void AbilitySystem::set_force_disabled(ObjectId id, uint32_t frame) {
    if (Obj* o = obj(id)) o->force_frame = frame;
}
bool AbilitySystem::has_force_ability(ObjectId id) const {
    const Obj* o = obj(id);
    if (!o || o->dead) return false;
    for (uint32_t t = 1; t <= kMaxAbilityType; ++t)
        if (info(t).force && has(*o, t)) return true;
    return false;
}
void AbilitySystem::set_ion_storm(ObjectId id, uint32_t frame) {
    if (Obj* o = obj(id)) o->ion_storm_frame = frame;
}
// ---- L1 systems: space fields (legacy docs/re/L1_S4_REMAINING.md §3.3) ----
void AbilitySystem::clear_nebula(ObjectId id, uint32_t frame) {
    Obj* o = obj(id);
    if (!o || o->nebula_frame == kNever) return;
    o->nebula_frame = kNever;
    // 0x39fb40 checks just the first two descriptor slots after clearing the lockout.
    const auto& slots = desc(*o).unit_abilities;
    for (size_t i = 0; i < 2 && i < slots.size(); ++i) {
        const auto t = slots[i].type;
        if (t && can(*o, t, true, true, frame)) event(AbilityEventKind::Ready, t, id, kNoObject, frame);
    }
}
void AbilitySystem::clear_ion_storm(ObjectId id) {
    if (Obj* o = obj(id)) o->ion_storm_frame = kNever;
}
bool AbilitySystem::nebula_stamped(ObjectId id) const {
    const Obj* o = obj(id);
    return o && o->nebula_frame != kNever;
}
bool AbilitySystem::nebula_lockout(ObjectId id, uint32_t frame) const {
    const Obj* o = obj(id);
    return o && in_nebula_lockout(*o, frame);
}
bool AbilitySystem::ion_storm_lockout(ObjectId id, uint32_t frame) const {
    const Obj* o = obj(id);
    return o && o->ion_storm_frame != kNever &&
           static_cast<float>(frame - o->ion_storm_frame) / static_cast<float>(cfg_.fps) < cfg_.ion_storm_shield_disable_time;
}
uint32_t AbilitySystem::cancel_active_abilities(ObjectId id, uint32_t frame) {
    Obj* o = obj(id);
    if (!o) return 0;
    uint32_t n = 0;
    for (uint32_t t = 0; t < kAbilitySlots; ++t) {
        if (!has(*o, t) || !active_state(*o, t) || !set_active(*o, t, false, frame, kNoObject)) continue;
        event(AbilityEventKind::Cancelled, static_cast<uint8_t>(t), id, kNoObject, frame);
        ++n;
    }
    return n;
}
bool AbilitySystem::ion_storm_shields_down(ObjectId victim, uint32_t frame) const { return ion_storm_lockout(victim, frame); }
void AbilitySystem::set_locomotor_busy(ObjectId id, bool busy) {
    if (Obj* o = obj(id)) o->locomotor_busy = busy ? 1 : 0;
    combat_->set_flag(id, combat::kUnitLocomotorBusy, busy);
}
void AbilitySystem::set_abilities_disabled(ObjectId id, bool off, uint32_t frame) {
    // cu8f t01 (legacy docs/re/CU8F_T01_T02_T07_RE.md §1.2): SAP_Disable_All 0x37b9e0 / SAP_Enable_All 0x37d7f0.
    Obj* o = obj(id);
    if (!o || o->sap_disabled == (off ? 1 : 0)) return;
    const auto automatic = [](ActivationStyle st) {
        const auto v = static_cast<uint8_t>(st);
        return (v >= 1 && v <= 5) || st == ActivationStyle::SkirmishAutomatic;
    };
    if (off) {
        // Every enabled, mode-allowed special of an automatic style, list order: Cancel (remove-all, reason 2) on the
        // owner, then its due-frame entry is dropped. [port] the register keeps the target for the Restore (restore);
        // the due frame is left as it is (the enable re-staggers every interval special that is enabled then).
        for (size_t i = 0; i < o->specials.size(); ++i) {
            SpecialState& sp = o->specials[i];
            const SpecialAbilityDesc& s = data_->specials[sp.desc];
            if (!allowed(s) || !enabled(*o, s) || !automatic(s.style) || !sp.applied) continue;
            const ObjectId was = sp.target != kNoObject ? sp.target : o->id;
            remove_special(*o, sp, frame);
            o = obj(id);  // remove_special never adds or erases objects; re-read for clarity
            if (!o) return;
            o->specials[i].restore = was;
        }
        o->sap_disabled = 1;
        return;
    }
    o->sap_disabled = 0;  // first (the restores below go through the normal, now ungated, apply)
    for (size_t i = 0; i < o->specials.size(); ++i) {
        SpecialState& sp = o->specials[i];
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (!allowed(s) || !enabled(*o, s)) continue;
        if (const int32_t iv = interval_of(s); iv > 0) {  // the SAP-init stagger (§4.3): one synced draw
            const auto now = static_cast<int32_t>(frame);
            sp.due = rng_ ? static_cast<uint32_t>(rng_->range_int(now, now + iv)) : frame;
        }
        const ObjectId t = sp.restore;
        if (t == kNoObject) continue;
        sp.restore = kNoObject;
        // Restore 0x48e9e0: re-apply (slot 30) on a still-live registered target.
        const Obj* to = obj(t);
        const bool live = to && !to->dead && (!to->combat_unit || alive_unit(t));
        if (!live || o->dead) continue;
        apply(*o, sp, t, -1, frame);
        o = obj(id);
        if (!o) return;
    }
}
bool AbilitySystem::abilities_disabled(ObjectId id) const {
    const Obj* o = obj(id);
    return o && o->sap_disabled != 0;
}
void AbilitySystem::set_corrupted(ObjectId id, bool on) {
    if (Obj* o = obj(id)) o->corrupted = on ? 1 : 0;
}
void AbilitySystem::set_weapons_disabled(ObjectId id, bool off) {
    if (Obj* o = obj(id)) o->weapons_disabled = off ? 1 : 0;
}
void AbilitySystem::set_garrison_count(ObjectId id, int32_t n) {
    if (Obj* o = obj(id)) o->garrison_count = n;
}
void AbilitySystem::set_special_enabled(int32_t player, uint32_t crc, bool on) {
    for (PlayerOverride& p : overrides_)
        if (p.player == player && p.crc == crc) {
            p.enabled = on ? 1 : 0;
            return;
        }
    overrides_.push_back(PlayerOverride{player, crc, static_cast<uint8_t>(on ? 1 : 0)});
}
void AbilitySystem::set_black_market_blocked(int32_t player, std::vector<uint32_t> crcs) {
    // P4 tactical: per-player blocked list, kept sorted / unique (lookup by binary search; order-independent input).
    if (player < 0) return;
    std::sort(crcs.begin(), crcs.end());
    crcs.erase(std::unique(crcs.begin(), crcs.end()), crcs.end());
    if (static_cast<size_t>(player) >= bm_blocked_.size()) bm_blocked_.resize(static_cast<size_t>(player) + 1);
    bm_blocked_[static_cast<size_t>(player)] = std::move(crcs);
}

void AbilityDisplay::set_text(const UnitAbilityRecord& record) {
    has_record = true;
    icon = record.alternate_icon_name;
    name = record.alternate_name_text;
    description = record.alternate_description_text;
}

std::optional<AbilityDisplay> ability_display(const AbilitySystem& system, ObjectId id, uint8_t type, uint32_t frame) {
    if (!system.has_ability(id, type)) return std::nullopt;
    AbilityDisplay out;
    if (const auto* record = system.record(id, type)) out.set_text(*record);
    out.active = system.is_active(id, type);
    out.autofire = system.is_autofire(id, type);
    out.enabled = out.active || system.can_activate(id, type, false, true, frame);
    const int32_t counter = system.countdown_counter(id, type), maximum = system.countdown_maximum(id, type);
    if (system.countdown_phase(id, type) == 0 && counter > 0 && maximum > 0)
        out.recharge = std::clamp(1.0f - static_cast<float>(counter) / static_cast<float>(maximum), 0.0f, 1.0f);
    return out;
}

}  // namespace alamo::tactical::abilities
