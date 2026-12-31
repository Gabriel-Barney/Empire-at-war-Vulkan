#include "slowing_beam.hpp"

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

using combat::ModList;

void slow_target(ClassCall& c, ObjectId target, float amount) {
    c.h.combat().set_unit_modifier(target, ModList::MaxSpeed, c.s.stacking_category, -amount, combat::kPermanent, c.h.desc(c.o).name_crc,
                                   c.o.id);
}

void release_target(ClassCall& c) {
    c.h.combat().remove_unit_modifiers_in_list(c.sp.target, ModList::MaxSpeed, c.o.id, c.h.desc(c.o).name_crc);
}

void slowing_parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = SlowingFields{p.number("Target_Speed_Decrease_Percent"), p.number("Target_Damage_Increase_Percent")};
}

}  // namespace alamo::tactical::abilities
