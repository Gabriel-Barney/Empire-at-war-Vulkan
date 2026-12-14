#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"

#include <algorithm>

#include "alamo/core/dmath.hpp"

namespace alamo::tactical::abilities {

using combat::HardpointKind;
using combat::ModKind;
using combat::ProjectileCategory;

namespace {

constexpr float kDegToRad = 0.017453292519943295f;

constexpr int32_t kAnimIdleBlockBlaster = 0x1e;  // Redirect_Blaster's block / redirect (0x709c90)

}  // namespace

// ================================================================================================
// hooks
// ================================================================================================

void AbilitySystem::begin_tick(uint32_t frame) {
    for (const Obj& o : objs_) refresh_stealth_flag(o, frame);
}

void AbilitySystem::before_units(uint32_t frame, SimRng& rng) {
    rng_ = &rng;
    mines_update(frame);  // OI abilities: mine objects' ProximityMineBehavior [port: serviced before the units]
    buzz_update(frame);   // mcx4 (§15): buzz-droid clouds' BuzzDroidsBehavior [port: after the mines]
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
    // 0x397e00 / 0x394eb0: with 41 / 34 active a unit fires only at the ability target, with the override.
    const Obj* u = obj(shooter);
    if (!u) return true;
    for (size_t k = 0; k < 2; ++k) {
        const uint32_t t = k == 0 ? kIonCannonShot : kLuckyShot;
        if (!u->active[t]) continue;
        const Obj* to = obj(target);
        const bool tmatch = target == u->shot_target[k] || (to && to->container != kNoObject && to->container == u->shot_target[k]);
        const bool hmatch = u->shot_hp[k] < 0 || target_hp == u->shot_hp[k];
        if (!tmatch || !hmatch) return false;
        if (u->shot_proj[k] >= 0) projectile = u->shot_proj[k];
        return true;
    }
    return true;
}

void AbilitySystem::shot_fired(ObjectId shooter, ObjectId target, int32_t /*target_hp*/, int32_t projectile, uint32_t frame) {
    Obj* u = obj(shooter);
    if (!u) return;
    // One volley (0x3a06a0): ion shot at the ion target with the override projectile turns 41 off.
    if (u->active[kIonCannonShot] && target == u->shot_target[0] && projectile == u->shot_proj[0] && projectile >= 0) {
        u->active[kIonCannonShot] = 0;
        sync_combat(*u);
        event(AbilityEventKind::Deactivated, kIonCannonShot, u->id, target, frame);
    }
    if (u->stealthed) break_stealth(*u, frame);  // firing breaks stealth (fade 0.3 s, render)
    // OI follow-up t01 (§4.14): WeaponBehavior 0x54d090 plays Attack (5) in the primary slot unless the type sets
    // Attack_Animation_Is_Overlay. Recorded only for owners whose melee gates read it (Arc / Generic / Eat) and only over
    // no running ability clip (the hold suspends the weapon) [port: variant 0, no draw; the idle replaces it at its end].
    if (host_.attack_overlay && !host_.attack_overlay(shooter) && anim_view(*u, frame).type < 0 &&
        (class_has(*u, SpecialClass::ArcSweep) || class_has(*u, SpecialClass::GenericAttack) ||
         class_has(*u, SpecialClass::EatAttack)))
        play_anim(*u, 5, {}, 0, false, 1.0f, kAnimWeaponShot, frame);
}

bool AbilitySystem::class_has(const Obj& o, SpecialClass cls) const {
    for (const SpecialState& sp : o.specials)
        if (data_->specials[sp.desc].cls == cls) return true;
    return false;
}

AbilitySystem::SpecialState* AbilitySystem::blast_state(Obj& o) {
    for (SpecialState& sp : o.specials)
        if (sp.applied && data_->specials[sp.desc].cls == SpecialClass::Blast) return &sp;
    return nullptr;
}

bool AbilitySystem::fire_gate(ObjectId shooter, const combat::HardpointDesc* hp, int32_t& projectile, float& damage_scale) {
    // REMAINING_GAPS §5.5 [H] (Fire_At 0x3825b0 steps 1 / 4): the special-weapon state counter (SAP pack +0x394).
    //   > 0 charging: every hard point and weapon of the unit refuses;
    //   < 0 charged: only WEAPON_SPECIAL (type 10) hard points fire, with Blast_Ability_Fire_Projectile_Type (+0x220)
    //       when set (else Fire_Projectile_Type +0x210), damage x Damage_Multiplier (special +0x17c).
    Obj* u = obj(shooter);
    if (!u || u->specials.empty()) return true;
    const SpecialState* sp = blast_state(*u);
    if (!sp || sp->counter == 0) return true;
    if (sp->counter > 0) return false;
    if (!hp || hp->kind != HardpointKind::WeaponSpecial) return false;
    if (hp->blast_projectile >= 0) projectile = hp->blast_projectile;
    damage_scale = data_->specials[sp->desc].damage_multiplier;
    return true;
}

void AbilitySystem::fire_done(ObjectId shooter, const combat::HardpointDesc* hp, uint32_t frame) {
    // §5.5: each charged shot does counter += 1; at 0 the charged state ends (meshes hidden, charged particle killed,
    // +0x398 := 0x3fffff) and normal fire resumes.
    Obj* u = obj(shooter);
    if (!u || u->specials.empty() || !hp || hp->kind != HardpointKind::WeaponSpecial) return;
    SpecialState* sp = blast_state(*u);
    if (!sp || sp->counter >= 0) return;
    sp->counter += 1;
    if (sp->counter == 0) remove_special(*u, *sp, frame);
}

float AbilitySystem::lucky_shot(ObjectId source, ObjectId victim, int32_t& hardpoint, Vec3 impact, bool has_impact) {
    // Take_Damage step 11 (3.4) [H].
    Obj* s = obj(source);
    if (!s) return 1.0f;
    Obj* c = s->container != kNoObject ? obj(s->container) : nullptr;
    const bool own = s->active[kLuckyShot] != 0;
    if (!own && !(c && c->active[kLuckyShot])) return 1.0f;
    const Obj* holder = own ? s : c;
    const Obj* vo = obj(victim);
    const ObjectId lt = holder->shot_target[1];
    const bool tmatch = victim == lt || (vo && vo->container != kNoObject && vo->container == lt);
    const bool hmatch = holder->shot_hp[1] < 0 || hardpoint == holder->shot_hp[1];
    if (!tmatch || !hmatch) return 1.0f;
    s->lucky_fired = 1;
    if (c) c->lucky_fired = 1;
    s->active[kLuckyShot] = 0;
    sync_combat(*s);
    const UnitAbilityRecord* r = own_record(*s, kLuckyShot);
    if (!r && c) r = record_of(*c, kLuckyShot);
    const float m = r ? r->combat.mult[static_cast<size_t>(ModKind::CauseDamage) - 1] : 1.0f;
    if (hardpoint < 0)  // hull hit: the hardpoint closest to the impact (0x394a80)
        hardpoint = combat_->closest_hardpoint(victim, has_impact ? impact : combat_->position(source), false);
    event(AbilityEventKind::Deactivated, kLuckyShot, source, victim, 0);
    return m;
}

namespace {
// (-180, 180] (0x20b6d0) [port: own form]
float wrap_deg(float a) {
    while (a > 180.0f) a = a - 360.0f;
    while (a <= -180.0f) a = a + 360.0f;
    return a;
}
float yaw_deg(Vec3 v) { return dmath::atan2(v.y, v.x) * (180.0f / dmath::kPiF); }
}  // namespace

bool AbilitySystem::redirect_shot(ObjectId victim, ObjectId target, const combat::ListenerShot& shot, float angle,
                                  uint32_t frame, SimRng& rng) {
    // 0x4cca10 (MCX4_T10_RE_ANSWERS §12): a new shot of the projectile's own type at the projectile's position, owned by
    // the victim's player, with the old shot's damage. With a target it is aimed at the target (led: launch_projectile);
    // without one (a block) its heading is the projectile's yaw + 180 + U(-angle, angle), level, and when a second draw
    // < 0.5 its pitch is U(-angle, angle) [port: dir.z = sin(pitch); the offset is symmetric, so the sign convention does
    // not matter]. The draws are synced (retail: game LCG for U, its own LCG for the 0.5 test).
    combat::ProjectileLaunch l;
    l.shooter = victim;
    l.owner = combat_->owner(victim);
    l.projectile = static_cast<uint32_t>(shot.projectile_desc);
    l.from = shot.pos;
    l.damage = shot.damage;
    l.sent_on = true;
    if (target != kNoObject) {
        l.target = target;
    } else {
        const float yaw = (yaw_deg(shot.dir) + 180.0f + rng.range_float(-angle, angle)) * kDegToRad;
        float pitch = 0.0f;
        if (rng.range_float(0.0f, 1.0f) < 0.5f) pitch = rng.range_float(-angle, angle) * kDegToRad;
        const float cp = dmath::cos(pitch);
        l.dir = Vec3{cp * dmath::cos(yaw), cp * dmath::sin(yaw), dmath::sin(pitch)};
        l.point = shot.pos;
    }
    return combat_->launch_projectile(l, frame);
}

bool AbilitySystem::damage_listener(ObjectId victim, ObjectId source, const combat::ListenerShot& shot, uint32_t frame,
                                    SimRng* rng) {
    // 4.6: style Take_Damage abilities of the victim, list order; the first that applies cancels.
    const int32_t projectile_desc = shot.projectile_desc;
    Obj* o = obj(victim);
    if (!o || o->sap_disabled || o->specials.empty() || projectile_desc < 0 || !rng) return false;  // SAP +0x28
    const combat::ProjectileDesc& pd = combat_->data().projectiles[static_cast<size_t>(projectile_desc)];
    for (SpecialState& sp : o->specials) {
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        if (s.style != ActivationStyle::TakeDamage || !allowed(s) || !enabled(*o, s)) continue;
        if (s.cls != SpecialClass::RedirectBlaster && s.cls != SpecialClass::AbsorbBlaster) continue;
        if (alive_unit(source) && !target_filter(s, source)) continue;  // shots from these categories / types
        if (s.cls == SpecialClass::RedirectBlaster) {
            // mcx4 t23 (vf30 0x709c90, MCX4_T10_RE_ANSWERS §12 / §12a) [H]: the redirect target is the shooter (the record
            // Take_Damage builds from the projectile pack's shooter id, 0x37d160): without one, or one the target filter
            // refuses, nothing happens. Categories 0, 5, 7 only (1, 2, 3, 4, 6, 8, 9 are ignored).
            if (!alive_unit(source)) continue;
            const ProjectileCategory c = pd.category;
            if (c != ProjectileCategory::Default && c != ProjectileCategory::StaticBomb && c != ProjectileCategory::Laser) continue;
            // Arc test on yaws: d = wrap(victim yaw - projectile yaw); -h < d < h with h = (360 - Reaction_Arc) / 2 means the
            // shot flies the way the victim faces (from behind): not blocked. [port] A hit without flight data (a queued
            // Damage_Delay hit) skips the arc test and sends no shot on.
            if (shot.flight) {
                const float d = wrap_deg(wrap_deg(yaw_deg(combat_->facing(victim))) - wrap_deg(yaw_deg(shot.dir)));
                const float h = (360.0f - s.reaction_arc_deg) / 2.0f;
                if (-h < d && d < h) {
                    // Turn_To_Face_Unblockable_Shots: a facing order to the arc edge overshot by 1.01 (the host gives it
                    // only while the victim's clip is idle-like, 0x27b5e0); the damage lands.
                    if (s.turn_to_face_unblockable && host_.face_direction) {
                        const float vy = wrap_deg(yaw_deg(combat_->facing(victim)));
                        const float ad = d < 0.0f ? -d : d;
                        const float ty = (d > 0.0f ? vy + (h - ad) * 1.01f : vy - (h - ad) * 1.01f) * kDegToRad;
                        host_.face_direction(victim, Vec3{dmath::cos(ty), dmath::sin(ty), 0.0f});
                    }
                    continue;
                }
            }
            // Redirect roll (< Projectile_Redirect_Chance_Modifier x Redirect_Chance): a new shot at the shooter; when the
            // roll fails or the shot cannot be made, the block roll: a new shot sent back with the
            // Max_Projectile_Redirection_Angle_In_Degrees spread. Either way the original shot is consumed.
            // a redirect or block plays Idle_Blockblaster (0x1e), 0xFFFF, one-shot, blend 0.1, speed 2 when the
            // primary clip is idle-like or a finished Idle_Blockblaster (the host tests that). A victim whose current clip
            // is Move (2) ends the listener "not handled" after the shot was sent on. cmb3 t08 (SAP_On_Take_Damage 0x37d160 ->
            // 0x37b580 [H]): the dispatcher then tries the victim's next Take_Damage ability; when none handles the hit, the
            // damage lands too.
            const bool moving_clip = host_.primary_clip && host_.primary_clip(victim) == 2;
            if (rng->range_float(0.0f, 1.0f) < pd.redirect_chance_modifier * s.redirect_chance &&
                (!shot.flight || redirect_shot(victim, source, shot, 0.0f, frame, *rng))) {
                event(AbilityEventKind::Redirected, 0, victim, source, frame);
                if (moving_clip) continue;  // cmb3 t08 (0x37b580 [H]): "not handled" - the next listener, then the damage
                queue_play(victim, kAnimIdleBlockBlaster, kDrawVariant, false, 0.1f, 2.0f, frame, true);
                return true;
            }
            // ledger: consumes Redirect_Blaster_Ability.Max_Projectile_Redirection_Angle_In_Degrees
            if (rng->range_float(0.0f, 1.0f) < pd.block_chance_modifier * s.block_chance &&
                (!shot.flight || redirect_shot(victim, kNoObject, shot, s.max_redirect_angle_deg, frame, *rng))) {
                event(AbilityEventKind::Blocked, 0, victim, source, frame);
                if (moving_clip) continue;  // cmb3 t08
                queue_play(victim, kAnimIdleBlockBlaster, kDrawVariant, false, 0.1f, 2.0f, frame, true);
                return true;
            }
        } else {
            // mcx4 t06 (Absorb_Blaster 0x6ee840 [H], MCX4_RE_ANSWERS_TACTICAL §7): never a MISSILE (1) or GRENADE (3) shot;
            // one roll < Absorb_Chance absorbs it and sets the victim's health to health + Projectile_Damage x
            // Damage_Absorb_Percentage + Damage_Absorb_Amount, clamped to [0, max] (0x3a89d0). [port] the roll is a synced draw
            // (retail draws from its own LCG 0x5324d0).
            if (pd.category == ProjectileCategory::Missile || pd.category == ProjectileCategory::Grenade) continue;
            if (rng->range_float(0.0f, 1.0f) < s.absorb_chance) {
                float h = combat_->health(victim) + pd.damage * s.damage_absorb_percentage + s.damage_absorb_amount;
                const float mx = combat_->max_health(victim);
                if (h > mx) h = mx;
                if (h < 0.0f) h = 0.0f;
                combat_->set_health(victim, h);
                event(AbilityEventKind::Blocked, 0, victim, source, frame);
                return true;
            }
        }
    }
    return false;
}

// ledger: consumes Tractor_Beam_Attack_Ability.Inaccuracy_Radius
bool AbilitySystem::corrupt_inaccuracy(ObjectId shooter, float& radius) const {
    // MCX4_T10_RE_ANSWERS §15: Corrupt_Systems' apply 0x71d4a0 copies Inaccuracy_Radius into the victim's pack +0x14; the
    // own-weapon inaccuracy 0x549f80 reads it while the victim is corrupted. [port] The pack is the applied
    // SpecialState of the corrupting user; with several, the lowest user id (retail keeps the last apply's pack).
    const Obj* v = obj(shooter);
    if (!v || !v->corrupted) return false;
    for (const Obj& o : objs_)
        for (const SpecialState& sp : o.specials) {
            const SpecialAbilityDesc& s = data_->specials[sp.desc];
            if (s.cls == SpecialClass::CorruptSystems && sp.applied && sp.target == shooter) {
                radius = s.inaccuracy_radius;
                return true;
            }
        }
    return false;
}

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
