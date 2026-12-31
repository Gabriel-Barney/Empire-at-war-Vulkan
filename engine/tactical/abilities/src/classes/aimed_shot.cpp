#include "aimed_shot.hpp"

#include <array>

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {
namespace {

uint8_t ability_of(AimedShot shot) { return shot == AimedShot::Ion ? kIonCannonShot : kLuckyShot; }

struct Shooters {  // the user itself, when a unit, then its live members
    std::array<AbilityObject*, 64> list{};
    size_t n = 0;
    AbilityObject* const* begin() const { return list.data(); }
    AbilityObject* const* end() const { return list.data() + n; }
};

Shooters shooters_of(ClassHost& h, AbilityObject& user) {
    Shooters u;
    if (user.combat_unit) u.list[u.n++] = &user;
    for (const ObjectId m : user.members) {
        AbilityObject* mo = h.obj(m);
        if (mo && !mo->dead && u.n < u.list.size()) u.list[u.n++] = mo;
    }
    return u;
}

// The first Projectile_Types_Override of the shooter's own record, else of the user's; -1: its weapon's own projectile.
int32_t shot_projectile(const ClassHost& h, const AbilityObject& user, const AbilityObject& shooter, uint8_t t) {
    const UnitAbilityRecord* r = h.own_record(shooter, t);
    if (!r) r = h.record_of(user, t);
    if (r)
        for (const int32_t p : r->projectile_override)
            if (p >= 0) return p;
    return -1;
}

// At the target of `holder`'s shot or a member of that team, and at the shot's hard point when one was chosen.
bool on_target(const ClassHost& h, const AbilityObject& holder, size_t k, ObjectId target, int32_t target_hp) {
    const AbilityObject* t = h.obj(target);
    const bool unit = target == holder.shot_target[k] || (t && t->container != kNoObject && t->container == holder.shot_target[k]);
    return unit && (holder.shot_hp[k] < 0 || target_hp == holder.shot_hp[k]);
}

}  // namespace

bool aimed_shot_apply(ClassCall& c, AimedShot shot, ObjectId target, int32_t hp) {  // 0x704980 / 0x706320
    auto& [h, o, sp, s, frame] = c;
    const uint8_t t = ability_of(shot);
    const auto k = static_cast<size_t>(shot);
    const Shooters shooters = shooters_of(h, o);
    if (o.active[t]) return false;
    for (const AbilityObject* u : shooters)
        if (u->active[t]) return false;
    if (!h.alive_unit(target) || !h.in_range(o, s, target)) return false;
    sp.applied = 1;
    sp.target = target;
    sp.hp = hp;
    sp.fired = 0;
    o.active[t] = 1;
    o.shot_target[k] = target;
    o.shot_hp[k] = hp;
    o.lucky_fired = 0;
    for (AbilityObject* u : shooters) {
        u->active[t] = 1;
        u->shot_target[k] = target;
        u->shot_hp[k] = hp;
        u->shot_proj[k] = shot_projectile(h, o, *u, t);
        u->lucky_fired = 0;
        h.combat().reset_weapon_burst(u->id);
        h.combat().order_attack(u->id, target, hp);
        h.sync_combat(*u);
    }
    h.event(AbilityEventKind::EffectOn, t, o.id, target, frame);
    return true;
}

void aimed_shot_update(ClassCall& c, AimedShot shot) {  // 0x704f50 / 0x706850
    auto& [h, o, sp, s, frame] = c;
    const uint8_t t = ability_of(shot);
    const auto k = static_cast<size_t>(shot);
    const AbilityObject* victim = h.obj(sp.target);
    if (!h.alive_unit(sp.target) || (victim && h.in_nebula_lockout(*victim, frame))) {
        h.remove_special(o, sp, frame);
        return;
    }
    const Shooters shooters = shooters_of(h, o);
    bool any = false;
    for (const AbilityObject* u : shooters)
        if (u->active[t] && h.can(*u, t, false, true, frame)) any = true;
    if (!any) {
        h.remove_special(o, sp, frame);
        return;
    }
    if (sp.hp >= 0 && !h.combat().hardpoint_targetable(sp.target, static_cast<uint32_t>(sp.hp))) {
        sp.hp = -1;  // chosen hardpoint died / untargetable
        o.shot_hp[k] = -1;
        for (AbilityObject* u : shooters) u->shot_hp[k] = -1;
    }
    for (const AbilityObject* u : shooters) {
        if (!u->active[t]) continue;
        if (h.combat().current_target(u->id) != sp.target || h.combat().ordered_hardpoint(u->id) != sp.hp)
            h.combat().order_attack(u->id, sp.target, sp.hp);
    }
}

void aimed_shot_remove(ClassCall& c, AimedShot shot) {  // 0x705250 / 0x7069e0
    auto& [h, o, sp, s, frame] = c;
    const uint8_t t = ability_of(shot);
    const auto k = static_cast<size_t>(shot);
    bool lucky = o.lucky_fired != 0, member_fired = false;
    for (AbilityObject* u : shooters_of(h, o)) {
        lucky = lucky || u->lucky_fired;
        if (u != &o && !u->active[t]) member_fired = true;  // its shot turned the ability off
        u->active[t] = 0;
        u->shot_target[k] = kNoObject;
        u->shot_hp[k] = -1;
        u->shot_proj[k] = -1;
        h.sync_combat(*u);
    }
    o.active[t] = 0;
    o.shot_target[k] = kNoObject;
    o.shot_hp[k] = -1;
    // Recharge (TACTICAL_GAPS §1.11 [H]): ion (0x705250) -> only a team-container owner with some member that fired;
    // a non-team owner never recharges on this path. Lucky -> only if the shot fired.
    if (shot == AimedShot::Ion ? (o.is_container && member_fired) : lucky) h.start_recharge(o, t);
    o.lucky_fired = 0;
}

bool aimed_shot_allowed(const ClassHost& h, const AbilityObject& shooter, ObjectId target, int32_t target_hp, int32_t& projectile) {
    for (const AimedShot shot : {AimedShot::Ion, AimedShot::Lucky}) {
        const auto k = static_cast<size_t>(shot);
        if (!shooter.active[ability_of(shot)]) continue;
        if (!on_target(h, shooter, k, target, target_hp)) return false;
        if (shooter.shot_proj[k] >= 0) projectile = shooter.shot_proj[k];
        return true;
    }
    return true;
}

void ion_shot_fired(ClassHost& h, AbilityObject& u, ObjectId target, int32_t projectile, uint32_t frame) {
    // One volley (0x3a06a0): ion shot at the ion target with the override projectile turns 41 off.
    if (!u.active[kIonCannonShot] || target != u.shot_target[0] || projectile != u.shot_proj[0] || projectile < 0) return;
    u.active[kIonCannonShot] = 0;
    h.sync_combat(u);
    h.event(AbilityEventKind::Deactivated, kIonCannonShot, u.id, target, frame);
}

float lucky_shot_factor(ClassHost& h, AbilityObject& source, ObjectId victim, int32_t& hardpoint, Vec3 impact, bool has_impact) {
    AbilityObject* team = source.container != kNoObject ? h.obj(source.container) : nullptr;
    const bool own = source.active[kLuckyShot] != 0;
    if (!own && !(team && team->active[kLuckyShot])) return 1.0f;
    if (!on_target(h, own ? source : *team, static_cast<size_t>(AimedShot::Lucky), victim, hardpoint)) return 1.0f;
    source.lucky_fired = 1;
    if (team) team->lucky_fired = 1;
    source.active[kLuckyShot] = 0;
    h.sync_combat(source);
    const UnitAbilityRecord* r = h.own_record(source, kLuckyShot);
    if (!r && team) r = h.record_of(*team, kLuckyShot);
    if (hardpoint < 0)  // hull hit: the hardpoint closest to the impact (0x394a80)
        hardpoint = h.combat().closest_hardpoint(victim, has_impact ? impact : h.combat().position(source.id), false);
    h.event(AbilityEventKind::Deactivated, kLuckyShot, source.id, victim, 0);
    return r ? r->combat.mult[static_cast<size_t>(combat::ModKind::CauseDamage) - 1] : 1.0f;
}

}  // namespace alamo::tactical::abilities
