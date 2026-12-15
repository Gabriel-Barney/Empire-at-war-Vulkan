#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"

#include <algorithm>
#include <iterator>

#include "alamo/core/dmath.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/run_coverage.hpp"

namespace alamo::tactical::abilities {

using combat::CombatSystem;
using combat::HardpointKind;
using combat::ModList;

// ================================================================================================
// construction / objects
// ================================================================================================

AbilitySystem::AbilitySystem(CombatSystem& combat, const AbilityData& data, AbilityConfig config)
    : combat_(&combat), data_(&data), cfg_(config) {
    if (cfg_.fps == 0) cfg_.fps = combat::kDefaultFps;
    combat_->set_hooks(this);
}

AbilitySystem::~AbilitySystem() { combat_->set_hooks(nullptr); }

void AbilitySystem::set_host(AbilityHost h) {
    host_ = std::move(h);
    // s78n t04 (TACTICAL_COMBAT §5.4.4 item 3a): the Combat_Bonus validate 0x6f4ff0 resolves a non-empty Specific_Faction
    // by name into +0x1c0; no match logs the retail error and leaves it null (the ally test applies). [port] A host
    // without the faction registry (no faction_index) resolves nothing and logs nothing.
    specific_faction_.assign(data_->specials.size(), -1);
    if (!host_.faction_index) return;
    for (size_t i = 0; i < data_->specials.size(); ++i) {
        const SpecialAbilityDesc& s = data_->specials[i];
        if (s.cls != SpecialClass::CombatBonus || s.specific_faction.empty()) continue;
        const int32_t f = host_.faction_index(s.specific_faction);
        if (f >= 0) specific_faction_[i] = f;
        else alamo::log::warnf("abilities", "Error: (%s) Unrecognized faction given for Specific_Faction value.", s.name.c_str());
    }
}

void squad_joint_half_extents(std::span<const SquadSlot> slots, float jiggle, float& hx, float& hy) {
    // s78n t02 (TACTICAL_COMBAT §5.4.4 item 1, 0x404450): the box starts at (0, 0, 0, 0), so it always holds the
    // container's own point; each member's slot +/- its half-extents widens it (members' live positions are not read).
    float lx = 0.0f, ux = 0.0f, ly = 0.0f, uy = 0.0f;
    for (const SquadSlot& m : slots) {
        lx = std::min(lx, m.along - m.hx);
        ux = std::max(ux, m.along + m.hx);
        ly = std::min(ly, m.side - m.hy);
        uy = std::max(uy, m.side + m.hy);
    }
    hx = (ux - lx) * 0.5f + jiggle;
    hy = (uy - ly) * 0.5f + jiggle;
}

void AbilitySystem::reserve(uint32_t objects, uint32_t events) {
    objs_.reserve(objects);
    events_.reserve(events);
    visuals_.reserve(events);  // the presentation copies (kVisualKeepFrames of entries)
    activations_.reserve(events);
}

void AbilitySystem::reindex_from(size_t first) {
    for (size_t i = first; i < objs_.size(); ++i) {
        const ObjectId id = objs_[i].id;
        if (id < 0 || id >= kDirectIds) continue;
        if (static_cast<size_t>(id) >= slot_by_id_.size()) slot_by_id_.resize(static_cast<size_t>(id) + 1 + slot_by_id_.size() / 2, -1);
        slot_by_id_[static_cast<size_t>(id)] = static_cast<int32_t>(i);
    }
}

int32_t AbilitySystem::find(ObjectId id) const {
    if (id >= 0 && id < kDirectIds) {
        if (static_cast<size_t>(id) >= slot_by_id_.size()) return -1;
        const int32_t j = slot_by_id_[static_cast<size_t>(id)];
        return j >= 0 && static_cast<size_t>(j) < objs_.size() && objs_[static_cast<size_t>(j)].id == id ? j : -1;
    }
    const auto it = std::lower_bound(objs_.begin(), objs_.end(), id, [](const Obj& o, ObjectId v) { return o.id < v; });
    if (it == objs_.end() || it->id != id) return -1;
    return static_cast<int32_t>(it - objs_.begin());
}
AbilitySystem::Obj* AbilitySystem::obj(ObjectId id) {
    const int32_t i = find(id);
    return i < 0 ? nullptr : &objs_[static_cast<size_t>(i)];
}
const AbilitySystem::Obj* AbilitySystem::obj(ObjectId id) const {
    const int32_t i = find(id);
    return i < 0 ? nullptr : &objs_[static_cast<size_t>(i)];
}

bool AbilitySystem::add_unit(const combat::UnitSpawn& s, uint32_t ability_desc, uint32_t frame, SimRng& rng,
                             ObjectId container) {
    if (ability_desc >= data_->objects.size()) return false;
    if (!objs_.empty() && s.id <= objs_.back().id) return false;
    const AbilityObjectDesc& d = data_->objects[ability_desc];
    Obj o;
    o.id = s.id;
    o.desc = ability_desc;
    o.owner = s.owner;
    o.container = container;
    o.combat_unit = 1;
    // 1. unit-ability slots, XML order; a later entry of the same Type replaces an earlier one.
    o.record.fill(-1);
    for (size_t i = 0; i < d.unit_abilities.size(); ++i) {
        const uint8_t t = d.unit_abilities[i].type;
        if (t >= 1 && t <= kMaxAbilityType) o.record[t] = static_cast<int16_t>(i);
    }
    o.cd.last_update = frame;
    // 2. hardpoints (combat unit): one synced Get_Int per hardpoint, HardPoints order. #417: with the type's ability slots
    // (activity off), which combat reads from its creation on (the missile-shield emitter).
    combat::UnitSpawn cs = s;
    cs.ability_state = combat_ability_state(d, {0, 0});
    if (!combat_->add_unit(cs, frame, rng)) return false;
    // 3. special-ability pack
    o.specials.reserve(d.specials.size());
    for (uint32_t si : d.specials) {
        SpecialState sp;
        sp.desc = si;
        o.specials.push_back(sp);
    }
    objs_.push_back(std::move(o));
    reindex_from(objs_.size() - 1);
    Obj& n = objs_.back();
    if (container != kNoObject) {
        if (Obj* c = obj(container)) {
            if (std::find(c->members.begin(), c->members.end(), n.id) == c->members.end()) c->members.push_back(n.id);
        }
    }
    // OI abilities: SAP init (first-due stagger draws, after the hardpoint draws [M]), automatic / event-driven
    // classes (auras give to the new unit), Active_By_Default (0x3a82a0, first two entries, §1.2 [H]).
    sap_init(n, frame, &rng);
    // GRAVITY_CONTROL_FIELD first service, one synced Get_Int(0, interval - 1) as every behaviour with an interval
    // >= 2 draws at attach (TACTICAL_GAPS §6.4) [port: drawn here, after the SAP draws].
    if (d.gravity_field) n.gravity_due = frame + static_cast<uint32_t>(rng.range_int(0, 59));
    update_emitter(n);
    const ObjectId nid = n.id;
    if (Obj* p = obj(nid)) auras_unit_added(*p, frame);
    if (Obj* p = obj(nid)) apply_automatic(*p, frame);
    if (Obj* p = obj(nid)) active_by_default(*p, frame);
    if (Obj* p = obj(nid)) sync_combat(*p);
    return true;
}

bool AbilitySystem::add_container(ObjectId id, uint32_t ability_desc, int32_t owner, std::span<const ObjectId> members,
                                  uint32_t frame, SimRng* rng) {
    if (ability_desc >= data_->objects.size()) return false;
    if (!objs_.empty() && id <= objs_.back().id) return false;
    const AbilityObjectDesc& d = data_->objects[ability_desc];
    Obj o;
    o.id = id;
    o.desc = ability_desc;
    o.owner = owner;
    o.is_container = 1;
    o.record.fill(-1);
    for (size_t i = 0; i < d.unit_abilities.size(); ++i) {
        const uint8_t t = d.unit_abilities[i].type;
        if (t >= 1 && t <= kMaxAbilityType) o.record[t] = static_cast<int16_t>(i);
    }
    o.cd.last_update = frame;
    o.members.assign(members.begin(), members.end());
    o.members.reserve(members.size() + 4);
    for (uint32_t si : d.specials) {
        SpecialState sp;
        sp.desc = si;
        o.specials.push_back(sp);
    }
    objs_.push_back(std::move(o));
    reindex_from(objs_.size() - 1);
    Obj& c = objs_.back();
    for (ObjectId m : c.members)
        if (Obj* mo = obj(m)) mo->container = id;
    sap_init(c, frame, rng);  // OI abilities
    apply_automatic(c, frame);
    if (Obj* p = obj(id)) active_by_default(*p, frame);  // team / company spawn 0x2a5a60 (§1.2)
    return true;
}

bool AbilitySystem::set_owner(ObjectId id, int32_t owner) {
    // S10-int: Change_Owner.
    Obj* o = obj(id);
    if (!o || o->dead) return false;
    o->owner = owner;
    if (o->combat_unit) combat_->set_owner(id, owner);
    return true;
}

void AbilitySystem::remove(ObjectId id) {
    spawn_object_removed(id);  // a Spawn_Ability's bomber or target (the removal broadcast)
    const int32_t i = find(id);
    if (i < 0) return;
    Obj& o = objs_[static_cast<size_t>(i)];
    for (SpecialState& sp : o.specials)
        if (sp.applied) remove_special(o, sp, 0);
    gravity_unit_dying(o, 0);  // a removed generator releases its units, a removed victim leaves the list
    const bool unit = o.combat_unit != 0;
    objs_.erase(objs_.begin() + i);
    reindex_from(static_cast<size_t>(i));
    for (Obj& c : objs_) {
        auto it = std::find(c.members.begin(), c.members.end(), id);
        if (it != c.members.end()) c.members.erase(it);
    }
    if (unit) combat_->remove_unit(id);
}

// ================================================================================================
// state helpers
// ================================================================================================

const UnitAbilityRecord* AbilitySystem::own_record(const Obj& o, uint32_t t) const {
    if (t >= kAbilitySlots) return nullptr;
    const int16_t r = o.record[t];
    return r < 0 ? nullptr : &desc(o).unit_abilities[static_cast<size_t>(r)];
}

const UnitAbilityRecord* AbilitySystem::record_of(const Obj& o, uint32_t t) const {
    // 0x397d90: own slot when U = 1 or not a team container; otherwise the member's record.
    if (info(t).per_unit || !o.is_container) return own_record(o, t);
    for (ObjectId m : o.members)
        if (const Obj* mo = obj(m))
            if (!mo->dead)
                if (const UnitAbilityRecord* r = own_record(*mo, t)) return r;
    return own_record(o, t);
}

bool AbilitySystem::has(const Obj& o, uint32_t t) const {
    if (t < 1 || t > kMaxAbilityType) return false;
    if (o.is_container && !info(t).per_unit) {  // 0x3986b0: any member has it
        for (ObjectId m : o.members)
            if (const Obj* mo = obj(m))
                if (!mo->dead && has(*mo, t)) return true;
        return false;
    }
    return o.record[t] >= 0;
}

bool AbilitySystem::active_state(const Obj& o, uint32_t t) const {
    // Is_Unit_Ability_Active (0x39b950) [H]
    if (t < 1 || t > kMaxAbilityType) return false;
    const AbilityTypeInfo& in = info(t);
    if (o.is_container && !in.per_unit) {
        bool any = false;
        for (ObjectId m : o.members) {
            const Obj* mo = obj(m);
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

bool AbilitySystem::in_nebula_lockout(const Obj& o, uint32_t frame) const {
    if (o.nebula_frame == kNever) return false;
    return static_cast<float>(frame - o.nebula_frame) / static_cast<float>(cfg_.fps) < cfg_.nebula_ability_disable_time;
}

bool AbilitySystem::alive_unit(ObjectId id) const { return combat_->alive(id); }

Vec3 AbilitySystem::position(const Obj& o) const {
    if (o.combat_unit) return combat_->position(o.id);
    for (ObjectId m : o.members)  // container: its first live member [port]
        if (alive_unit(m)) return combat_->position(m);
    return Vec3{};
}

bool AbilitySystem::can(const Obj& o, uint32_t t, bool check_recharge, bool check_nebula, uint32_t frame) const {
    // Can_Activate_Unit_Ability (0x39b480), gates in order [H].
    if (t < 1 || t > kMaxAbilityType) return false;                                   // 1
    if (o.dead) return false;
    if (check_nebula && in_nebula_lockout(o, frame)) return false;                    // 2
    const AbilityTypeInfo& in = info(t);
    if (in.force && o.force_frame != kNever) {                                        // 3
        float elapsed = static_cast<float>(frame - o.force_frame) / static_cast<float>(cfg_.fps);
        if (elapsed < 0.1f) elapsed = 0.0f;
        if (elapsed <= cfg_.force_ability_disable_time) return false;
    }
    if (desc(o).garrison_style && o.garrison_count == 0) return false;               // 4
    if (o.sap_disabled) return false;                                                 // 5
    if (o.corrupted) return false;                                                    // 6
    if (check_recharge && desc(o).countdown && o.cd.blocks_activation(t)) return false;  // 7
    if (o.is_container) {                                                             // 8
        for (ObjectId m : o.members) {
            const Obj* mo = obj(m);
            if (!mo || mo->dead) continue;
            if (!can(*mo, t, true, check_nebula, frame)) return false;
        }
    }
    if (o.locomotor_busy) return false;                                               // 9
    // 10 per-type checks (combat-side ones only for combat units)
    const ObjectId id = o.id;
    switch (t) {
        case kDefend:
            if (!o.combat_unit) break;
            if (combat_->ion_stunned(id, frame)) return false;
            if (!(combat_->data().units[combat_->desc_index(id)].shield_points > 0.0f)) return false;
            if (o.ion_storm_frame != kNever &&
                static_cast<float>(frame - o.ion_storm_frame) / static_cast<float>(cfg_.fps) < cfg_.ion_storm_shield_disable_time)
                return false;
            if (combat_->shield_lockout(id, frame)) return false;
            if (combat_->shield_regen_blocked(id)) return false;  // 0x549460 reads +0x131 (HARDPOINT_DISABLED §9.2)
            break;
        case kInterdict:
            if (o.gravity_well_destroyed) return false;
            break;
        case kHunt:
            if (locked(o)) return false;  // movement locked (0x39ad40, A1_READINGS §28.9)
            break;
        case kCaptureVehicle:
        case kTargetedInvulnerability:
        case kAreaEffectStun:
        case kAreaEffectHeal:
        case kAreaEffectConvert:
        case kCorruptSystems:
            if (desc(o).garrison_style) return false;
            break;
        case kTractorBeam:
            if (o.combat_unit && combat_->live_hardpoints(id, HardpointKind::TractorBeam) == 0) return false;
            if (o.weapons_disabled) return false;
            break;
        case kEnergyWeapon:
        case kLuckyShot:
        case kSuperLaser:
            if (o.weapons_disabled) return false;
            break;
        case kFireLobbingSuperweapon:  // TRU1 t01 (0x39b480 case 0x2f): the owner's tactical player, and base power when the
            // type has Requires_Base_Power (type +0x8b); no readiness, range or SpecialWeaponsAllowed test here
            if (o.owner < 0) return false;
            if (o.combat_unit && combat_->data().units[combat_->desc_index(id)].requires_base_power && !combat_->has_base_power(o.owner))
                return false;
            break;
        case kForceSight:  // case 0x34 (§4.14; the §2.4 row read "SABER_THROW"): no ability of the owner busy (0x39a350)
            if (anim_busy(o, frame)) return false;
            break;
        case kLeechShields:
        case kBlast:
            if (o.combat_unit && combat_->live_hardpoints(id, HardpointKind::WeaponSpecial) == 0) return false;
            break;
        case kShieldFlare:
            if (o.combat_unit && !(combat_->shield_fraction(id) > 0.0f)) return false;
            break;
        case kPlaceRemoteBomb: {  // mcx4 (ABILITIES_HARDPOINTS §2.4): the owner's live remote bombs < the cap
            // ledger: consumes GameConstants.Max_Remote_Bombs_Per_Player
            int32_t n = 0;
            for (const RemoteBomb& b : remote_bombs_) {
                if (b.player != o.owner) continue;
                for (size_t i = 0; i < combat_->projectile_count(); ++i)  // [M] only bombs still in the world count
                    if (combat_->projectile(i).serial == b.serial && combat_->projectile(i).alive) {
                        ++n;
                        break;
                    }
            }
            if (n >= cfg_.max_remote_bombs_per_player) return false;
            break;
        }
        case kDeploySquad:  // the SPAWN_SQUADRON state is 4 (host query, STATION_HANGARS_SOUND §2.5) and >= 1 live bay
            if (o.combat_unit && combat_->live_hardpoints(id, HardpointKind::FighterBay) == 0) return false;
            if (host_.squadron_deploy_ready && !host_.squadron_deploy_ready(id)) return false;
            break;
        case kDeployTroopers:  // cu8f t06 (0x58f840, CU8F_T04_T06_RE §3.2): live deployed squads < Max_Num_Spawned_Objects
            if (const UnitAbilityRecord* r = record_of(o, t); r && r->max_spawned_objects >= 0 && live_squads(o) >= r->max_spawned_objects)
                return false;
            break;
        default: break;
    }
    return true;
}

float AbilitySystem::own_recharge_bonus(const Obj& o) const {
    // list 9 of the object's own ModifierSet only (owner player's set not merged), with its clamps.
    if (!o.combat_unit) return 0.0f;
    const combat::ModifierSet* set = combat_->modifiers_of(o.id);
    return set ? combat::reduce_list(nullptr, set, ModList::AbilityRecharge) : 0.0f;
}

void AbilitySystem::start_active(Obj& o, uint32_t t) {
    const UnitAbilityRecord* r = record_of(o, t);
    if (r && desc(o).countdown) o.cd.start_active(t, r->expiration_seconds, cfg_.fps);
}

void AbilitySystem::start_recharge(Obj& o, uint32_t t) {
    const UnitAbilityRecord* r = record_of(o, t);
    if (r && desc(o).countdown) o.cd.start_recharge(t, r->recharge_seconds, own_recharge_bonus(o), cfg_.fps);
}

void AbilitySystem::deactivate_early(Obj& o, uint32_t t, uint32_t frame) {
    const UnitAbilityRecord* r = record_of(o, t);
    if (!r || !desc(o).countdown) return;
    if (o.cd.deactivate_early(t, r->recharge_seconds, own_recharge_bonus(o), cfg_.fps))
        event(AbilityEventKind::Ready, static_cast<uint8_t>(t), o.id, kNoObject, frame);
}

const char* ability_event_kind_name(AbilityEventKind k) {
    static constexpr const char* kNames[] = {
        "Activated",
        "Deactivated",
        "Ready",
        "Ended",
        "Unhandled",
        "TargetIssued",
        "PendingFired",
        "Immobilised",
        "Released",
        "InterdictOn",
        "InterdictOff",
        "StealthOn",
        "StealthBroken",
        "StealthDetected",
        "EffectOn",
        "Zap",
        "Redirected",
        "Blocked",
        "EnginesOffline",
        "SelfDamage",
        "SpawnObject",
        "MoveOrder",
        "StopOrder",
        "OwnerChanged",
        "Deployed",
        "MineTriggered",
        "Stunned",
        "EnginesOnline",
        "RemoveSilently",
        "MarkerTossed",
        "BribeRefused",
        "Lured",
        "GravityFieldPower",
        "GravitySlow",
        "TrooperReleased",
        "BribeApplied",
        "StealthRevealed",
    };
    static_assert(std::size(kNames) == static_cast<size_t>(kLastAbilityEventKind) + 1);
    const auto i = static_cast<size_t>(k);
    return i < std::size(kNames) ? kNames[i] : "";
}

void AbilitySystem::event(AbilityEventKind k, uint8_t type, ObjectId id, ObjectId target, uint32_t frame) {
    AbilityEvent e;
    e.kind = k;
    e.type = type;
    e.id = id;
    e.target = target;
    e.frame = frame;
    events_.push_back(e);
    if (coverage::Recorder* rec = coverage::recorder()) {  // #1666 run coverage (observational)
        const Obj* o = obj(id);
        rec->count(coverage::Table::Abilities, o ? std::string_view(desc(*o).name) : std::string_view("<none>"),
                   ability_type_info(type).name, ability_event_kind_name(k));
    }
    if (k == AbilityEventKind::EffectOn) {  // the presentation copy (never read by the sim)
        if (!activations_.empty() && activations_.front().frame + kVisualKeepFrames < frame)
            std::erase_if(activations_, [frame](const AbilityActivation& v) { return v.frame + kVisualKeepFrames < frame; });
        uint32_t special = 0xFFFFFFFFu;  // the special the unit ability forwarded to (light effects)
        if (const Obj* o = obj(id))
            for (const SpecialState& sp : o->specials)
                if (sp.trigger == type) {
                    special = sp.desc;
                    break;
                }
        activations_.push_back({frame, type, id, target, ++activation_serial_, special});
    }
}

void AbilitySystem::sync_combat(Obj& o) {
    // Mod_Multiplier (system B) reads the first two Unit_Abilities_Data entries where Is_Active. #417: one hand-over of
    // the unit's state when either slot's activity changed.
    if (!o.combat_unit || o.dead) return;
    const AbilityObjectDesc& d = desc(o);
    std::array<uint8_t, 2> act{0, 0};
    bool changed = false;
    for (size_t s = 0; s < 2; ++s) {
        act[s] = combat_->ability_active(o.id, static_cast<int>(s)) ? uint8_t{1} : uint8_t{0};
        if (s >= d.unit_abilities.size()) continue;
        const uint8_t on = active_state(o, d.unit_abilities[s].combat.ability_type) ? uint8_t{1} : uint8_t{0};
        changed = changed || on != act[s];
        act[s] = on;
    }
    if (changed) combat_->set_ability_state(o.id, combat_ability_state(d, act));
}

void AbilitySystem::restore_combat_states() {
    for (const Obj& o : objs_) {
        if (!o.combat_unit || !combat_->has_unit(o.id)) continue;
        const std::array<uint8_t, 2> act{combat_->ability_active(o.id, 0) ? uint8_t{1} : uint8_t{0},
                                         combat_->ability_active(o.id, 1) ? uint8_t{1} : uint8_t{0}};
        combat_->restore_ability_state(o.id, combat_ability_state(desc(o), act));
    }
}

void AbilitySystem::update_emitter(Obj& o) {
    // 4.3: radius = passive, overridden by unit ability 32's Effective_Radius, overridden by 63's
    // while jamming; an emitter while 32 is active, the passive radius is > 0 or jamming runs.
    if (!o.combat_unit || o.dead) return;
    const float passive = combat_->data().units[combat_->desc_index(o.id)].passive_missile_shield_radius;
    float r = passive;
    if (const UnitAbilityRecord* r32 = own_record(o, kMissileShield))
        if (r32->effective_radius > 0.0f) r = r32->effective_radius;
    bool jamming = false;
    for (const SpecialState& sp : o.specials)
        if (sp.applied && data_->specials[sp.desc].cls == SpecialClass::SensorJamming) jamming = true;
    if (jamming)
        if (const UnitAbilityRecord* r63 = own_record(o, kSensorJamming))
            if (r63->effective_radius > 0.0f) r = r63->effective_radius;
    const bool emitter = active_state(o, kMissileShield) || passive > 0.0f || jamming;
    combat_->set_emitter_radius(o.id, emitter ? r : 0.0f);
}

void AbilitySystem::immobilize(Obj& o, int32_t delta, uint32_t frame) {
    // 0x3a8e50 (A1_READINGS §28.8): +1 / -1 clamped at 0.
    const int32_t before = o.immobilize;
    o.immobilize = std::max<int32_t>(0, before + delta);
    if (before == 0 && o.immobilize > 0) event(AbilityEventKind::Immobilised, 0, o.id, kNoObject, frame);
    if (before > 0 && o.immobilize == 0) event(AbilityEventKind::Released, 0, o.id, kNoObject, frame);
}

}  // namespace alamo::tactical::abilities
