// Energy_Weapon_Attack_Ability (3.6): a beam that damages the target every frame.
#include "energy_weapon.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {  // 0x6f9ad0 [M]
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.in_range(o, s, target)) return false;
    if (!h.set_active(o, kEnergyWeapon, true, frame, target)) return false;
    h.start_active(o, kEnergyWeapon);
    sp.applied = 1;
    sp.target = target;
    h.event(AbilityEventKind::EffectOn, kEnergyWeapon, o.id, target, frame);
    return true;
}

void update(ClassCall& c) {  // 0x6f9e60 [M]
    auto& [h, o, sp, s, frame] = c;
    if (!still_on_target(c, kEnergyWeapon)) {
        h.remove_special(o, sp, frame);
        return;
    }
    combat::DamageRequest r;
    r.victim = sp.target;
    r.amount = class_fields<EnergyWeaponFields>(s).damage_per_frame;
    r.kind = combat::kKindNormal;
    r.source = o.id;
    r.hardpoint = h.combat().choose_target_hardpoint(o.id, sp.target);
    h.combat().take_damage(r, frame);
}

void remove(ClassCall& c) {
    if (!c.h.active_state(c.o, kEnergyWeapon)) return;
    c.h.set_active(c.o, kEnergyWeapon, false, c.frame, kNoObject);
    c.h.deactivate_early(c.o, kEnergyWeapon, c.frame);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) { s.fields = EnergyWeaponFields{p.number("Damage_Per_Frame")}; }

}  // namespace

const ClassRules kEnergyWeaponRules{.accepts = accepts_paired_unit, .apply = apply, .update = update, .remove = remove, .parse = parse};

}  // namespace alamo::tactical::abilities
