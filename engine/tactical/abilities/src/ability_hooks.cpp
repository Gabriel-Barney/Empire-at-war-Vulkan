#include "alamo/tactical/abilities/ability_system.hpp"

#include <algorithm>

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "class_rules.hpp"
#include "classes/aimed_shot.hpp"
#include "classes/blast.hpp"
#include "classes/class_tools.hpp"
#include "classes/corrupt_systems.hpp"
#include "classes/stealth.hpp"

namespace alamo::tactical::abilities {

using combat::HardpointKind;

// ================================================================================================
// hooks
// ================================================================================================

void AbilitySystem::begin_tick(uint32_t frame) {
    for (const Obj& o : objs_) refresh_stealth_flag(*this, o, frame);
}

void AbilitySystem::before_units(uint32_t frame, SimRng& rng) {
    rng_ = &rng;
    service_classes(*this, frame);  // [port] mines and buzz-droid clouds before the units
    for (size_t i = objs_.size(); i-- > 0;) {  // team containers, newest first [port]
        if (!objs_[i].is_container) continue;
        const ObjectId id = objs_[i].id;
        update_countdown(objs_[i], frame);
        if (Obj* o = obj(id)) try_pending(*o, frame);
        if (Obj* o = obj(id)) behaviors_service(*o, frame);  // OI abilities
        if (Obj* o = obj(id)) sap_update(*o, frame);
    }
}

void AbilitySystem::unit_begin(ObjectId id, uint32_t frame, SimRng& rng) {
    // Per unit (ABILITIES_HARDPOINTS 6.2): countdown -> TARGETING (OI abilities: the pending targeted ability first,
    // 0x565de0, then the scan in combat) ; behaviours (HUNT, SELF_DESTRUCT, CONFUSE) [M: after the pending retry].
    rng_ = &rng;
    if (Obj* o = obj(id)) update_countdown(*o, frame);
    if (Obj* o = obj(id)) try_pending(*o, frame);
    if (Obj* o = obj(id)) behaviors_service(*o, frame);
}

void AbilitySystem::unit_after_targeting(ObjectId id, uint32_t frame, SimRng& rng) {
    rng_ = &rng;
    // OI abilities: Issue_Auto_Target for a target the scan just acquired -> the autofire driver (§1.3); a squad
    // member's acquisition also drives its container's abilities (team targeting) [port: the first live member].
    if (combat_->acquired_target(id)) {
        const ObjectId tgt = combat_->auto_target(id);
        if (Obj* o = obj(id)) autofire_driver(*o, tgt, frame);
        if (Obj* o = obj(id); o && o->container != kNoObject) {
            const ObjectId cid = o->container;
            if (Obj* c = obj(cid)) {
                ObjectId first = kNoObject;
                for (ObjectId m : c->members)
                    if (alive_unit(m)) {
                        first = m;
                        break;
                    }
                if (first == id) autofire_driver(*c, tgt, frame);
            }
        }
    }
    if (Obj* o = obj(id)) sap_update(*o, frame);
}

bool AbilitySystem::shot_allowed(ObjectId shooter, ObjectId target, int32_t target_hp, int32_t& projectile) {
    const Obj* u = obj(shooter);
    if (!u) return true;
    if (u->active[kIonCannonShot] || u->active[kLuckyShot])
        return aimed_shot_allowed(*this, *u, target, target_hp, projectile);

    // 0x397e00 queries slot zero on an object-target shot. No search of the remaining slots or projectile list.
    const auto& slots = desc(*u).unit_abilities;
    if (target == kNoObject || slots.empty()) return true;
    const UnitAbilityRecord& first = slots.front();
    if (first.type == kIonCannonShot || first.type == kLuckyShot || first.projectile_override.empty()) return true;
    if (first.projectile_override.front() >= 0 && active_state(*u, first.type)) projectile = first.projectile_override.front();
    return true;
}

void AbilitySystem::shot_fired(ObjectId shooter, ObjectId target, int32_t /*target_hp*/, int32_t projectile, uint32_t frame) {
    Obj* u = obj(shooter);
    if (!u) return;
    ion_shot_fired(*this, *u, target, projectile, frame);
    if (u->stealthed) break_stealth(*this, *u, frame);  // firing breaks stealth (fade 0.3 s, render)
    // OI follow-up t01 (§4.14): WeaponBehavior 0x54d090 plays Attack (5) in the primary slot unless the type sets
    // Attack_Animation_Is_Overlay. Recorded only for owners whose melee gates read it (Arc / Generic / Eat) and only over
    // no running ability clip (the hold suspends the weapon) [port: variant 0, no draw; the idle replaces it at its end].
    if (host_.attack_overlay && !host_.attack_overlay(shooter) && anim_view(*u, frame).type < 0 &&
        std::any_of(u->specials.begin(), u->specials.end(), [this](const SpecialState& sp) {
            const ClassRules* rules = class_rules(desc(sp).cls);
            return rules && rules->watches_shot_clips;
        }))
        play_anim(*u, kAnimAttack, {}, 0, false, 1.0f, kAnimWeaponShot, frame);
}

bool AbilitySystem::fire_gate(ObjectId shooter, const combat::HardpointDesc* hp, int32_t& projectile, float& damage_scale) {
    const Obj* u = obj(shooter);
    return !u || blast_fire_gate(*this, *u, hp, projectile, damage_scale);
}

void AbilitySystem::fire_done(ObjectId shooter, const combat::HardpointDesc* hp, uint32_t frame) {
    if (Obj* u = obj(shooter)) blast_shot_fired(*this, *u, hp, frame);
}

float AbilitySystem::lucky_shot(ObjectId source, ObjectId victim, int32_t& hardpoint, Vec3 impact, bool has_impact) {
    Obj* s = obj(source);
    return s ? lucky_shot_factor(*this, *s, victim, hardpoint, impact, has_impact) : 1.0f;
}

bool AbilitySystem::damage_listener(ObjectId victim, ObjectId source, const combat::ListenerShot& shot, uint32_t frame,
                                    SimRng* rng) {
    // 4.6: style Take_Damage abilities of the victim, list order; the first that applies cancels.
    Obj* o = obj(victim);
    if (!o || o->sap_disabled || shot.projectile_desc < 0 || !rng) return false;  // SAP +0x28
    for (SpecialState& sp : o->specials) {
        const SpecialAbilityDesc& s = desc(sp);
        const ClassRules* rules = class_rules(s.cls);
        if (!rules || !rules->take_damage || s.style != ActivationStyle::TakeDamage || !allowed(s) || !enabled(*o, s)) continue;
        if (alive_unit(source) && !target_filter(s, source)) continue;  // shots from these categories / types
        ClassCall c{*this, *o, sp, s, frame};
        if (rules->take_damage(c, source, shot, *rng)) return true;
    }
    return false;
}

bool AbilitySystem::corrupt_inaccuracy(ObjectId shooter, float& radius) const { return corrupted_inaccuracy(*this, shooter, radius); }

void AbilitySystem::move_ordered(ObjectId id, uint32_t frame) {
    // MCX4_T10_RE_ANSWERS §13 [H]: a new move order (0x4f6b60 -> 0x37ca30 -> slot 22 0x48e3c0) ends at once the applied
    // effects of every special ability of the mover that is enabled for its owner and has Terminate_Effect_On_Move_Command
    // (slot 15 with reason 3: the remove step of each effect whose target still exists). FoC: Earthquake, Force_Telekinesis,
    // Cable.
    for (size_t i = 0;; ++i) {
        Obj* o = obj(id);
        if (!o || o->dead || i >= o->specials.size()) return;
        SpecialState& sp = o->specials[i];
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (!s.terminate_on_move || !sp.applied || !enabled(*o, s)) continue;
        remove_special(*o, sp, frame);
    }
}

void AbilitySystem::set_type_special_enabled(int32_t player, uint32_t desc, uint32_t crc, bool on) {
    for (TypeOverride& t : type_overrides_)
        if (t.player == player && t.desc == desc && t.crc == crc) {
            t.enabled = on ? 1 : 0;
            return;
        }
    type_overrides_.push_back(TypeOverride{player, desc, crc, static_cast<uint8_t>(on ? 1 : 0)});
}

bool AbilitySystem::special_enabled(ObjectId id, uint32_t crc) const {
    const Obj* o = obj(id);
    if (!o) return false;
    for (const SpecialState& sp : o->specials) {
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (s.name_crc == crc) return enabled(*o, s);
    }
    return false;
}

void AbilitySystem::hardpoint_online(ObjectId owner, uint32_t index, HardpointKind kind, uint32_t frame) {
    // Set_System_Online(on) (0x384d00), ability side (legacy docs/re/HARDPOINT_DISABLED.md §9). No live-count check.
    Obj* o = obj(owner);
    if (!o || o->dead) return;
    switch (kind) {
        case HardpointKind::Engine:  // §9.1: host engines back on; TURBO / SPOILER_LOCK not re-activated
            event(AbilityEventKind::EnginesOnline, 0, owner, kNoObject, frame);
            break;
        case HardpointKind::GravityWell:  // §9.3 (0x3a89c0): +0x3ca := 0; INTERDICT activatable, not re-activated
            o->gravity_well_destroyed = 0;
            break;
        case HardpointKind::EnableSpecialAbility: {  // §9.6: enable on all the player's objects of the owner's type
            const uint32_t crc = combat_ ? combat_->hardpoint_special_ability(owner, index) : 0u;
            if (crc != 0) set_type_special_enabled(o->owner, o->desc, crc, true);
            break;
        }
        default: break;  // shield (combat side clears the regen block; DEFEND not re-activated), weapons, bays, tractor
    }
}

void AbilitySystem::hardpoint_offline(ObjectId owner, uint32_t index, HardpointKind kind, bool last, bool destroyed,
                                      uint32_t frame) {
    // Set_System_Online(off) (0x384d00), ability side.
    Obj* o = obj(owner);
    if (!o || o->dead) return;
    switch (kind) {
        case HardpointKind::Engine:
            if (!last) break;
            if (active_state(*o, kTurbo)) set_active(*o, kTurbo, false, frame, kNoObject);
            if (active_state(*o, kSpoilerLock)) set_active(*o, kSpoilerLock, false, frame, kNoObject);
            event(AbilityEventKind::EnginesOffline, 0, owner, kNoObject, frame);
            events_.back().value = destroyed ? 1 : 0;
            break;
        case HardpointKind::ShieldGenerator:
            if (last && active_state(*o, kDefend)) set_active(*o, kDefend, false, frame, kNoObject);
            break;
        case HardpointKind::GravityWell:
            if (active_state(*o, kInterdict)) set_active(*o, kInterdict, false, frame, kNoObject);
            o->gravity_well_destroyed = 1;
            break;
        case HardpointKind::EnableSpecialAbility: {  // §9.6: disable on all the player's objects of the owner's type
            const uint32_t crc = combat_ ? combat_->hardpoint_special_ability(owner, index) : 0u;
            if (crc != 0) set_type_special_enabled(o->owner, o->desc, crc, false);
            break;
        }
        default: break;
    }
}

void AbilitySystem::unit_dying(ObjectId id, uint32_t frame) {
    Obj* o = obj(id);
    if (!o) return;
    for (SpecialState& sp : o->specials)
        if (sp.applied) remove_special(*o, sp, frame);
    if (o->interdicting) interdict(*o, false, frame);
    o->stealthed = 0;
    if (o->lure_on || o->lure_effect != kNoObject) lure_deactivate(*o, frame);  // cu8f t06 [port]: the effect goes with it
    gravity_unit_dying(*o, frame);  // TRU1 t03
    o->dead = 1;
}

void AbilitySystem::ion_stunned(ObjectId id, uint32_t frame) {
    Obj* o = obj(id);
    if (o && !o->dead && active_state(*o, kDefend)) set_active(*o, kDefend, false, frame, kNoObject);
}

void AbilitySystem::units_removed() {
    size_t w = 0;
    for (size_t i = 0; i < objs_.size(); ++i) {
        if (objs_[i].combat_unit && !combat_->has_unit(objs_[i].id)) continue;
        if (w != i) objs_[w] = std::move(objs_[i]);
        ++w;
    }
    objs_.erase(objs_.begin() + static_cast<std::ptrdiff_t>(w), objs_.end());
    reindex_from(0);
    for (Obj& g : objs_)  // removed units leave the gravity field lists
        g.gravity_list.erase(std::remove_if(g.gravity_list.begin(), g.gravity_list.end(), [this](ObjectId m) { return find(m) < 0; }),
                             g.gravity_list.end());
    for (Obj& c : objs_) {
        if (!c.is_container) continue;
        c.members.erase(std::remove_if(c.members.begin(), c.members.end(), [this](ObjectId m) { return find(m) < 0; }),
                        c.members.end());
    }
}

}  // namespace alamo::tactical::abilities
