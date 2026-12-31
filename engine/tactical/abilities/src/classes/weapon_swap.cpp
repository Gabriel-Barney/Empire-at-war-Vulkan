// Permanent_Weapon_Swap_Ability (TACTICAL_GAPS §2.3): obj +0x324 := Weapon_Index [port: team -> members].
#include "weapon_swap.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId, int32_t) {
    combat::CombatSystem& cs = c.h.combat();
    const int32_t index = class_fields<WeaponSwapFields>(c.s).weapon_index;
    c.sp.applied = 1;
    if (c.o.combat_unit) cs.set_weapon_index(c.o.id, index);
    else
        for (const ObjectId m : c.o.members)
            if (cs.has_unit(m)) cs.set_weapon_index(m, index);
    c.h.event(AbilityEventKind::EffectOn, c.sp.trigger, c.o.id, kNoObject, c.frame);
    return true;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) { s.fields = WeaponSwapFields{p.e.int_or("Weapon_Index", 0)}; }

}  // namespace

const ClassRules kWeaponSwapRules{.apply = apply, .parse = parse, .service_frames = 0, .automatic = true};

}  // namespace alamo::tactical::abilities
