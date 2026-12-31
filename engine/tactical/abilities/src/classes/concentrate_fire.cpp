// Concentrate_Fire_Attack_Ability (3.5): every armed unit of the player near the user attacks the target, which is slowed.
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"
#include "slowing_beam.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {  // 0x6f5550
    auto& [h, o, sp, s, frame] = c;
    combat::CombatSystem& cs = h.combat();
    const UnitAbilityRecord* r37 = h.record_of(o, kConcentrateFire);
    if (!r37 || !(r37->expiration_seconds > 0.0f) || !h.desc(o).countdown) return false;
    if (!h.alive_unit(target) || !h.in_range(o, s, target)) return false;
    const Vec3 at = h.position(o);
    const size_t count = cs.unit_count();
    for (size_t i = 0; i < count; ++i) {  // owner's units within Effective_Radius, ascending id
        const ObjectId u = cs.unit_id_at(i);
        if (cs.owner(u) != o.owner || !cs.can_attack(u)) continue;
        if (const AbilityObject* uo = h.obj(u); uo && h.active_state(*uo, kHunt)) continue;
        if (combat::distance_xy(at, cs.position(u)) > r37->effective_radius) continue;
        cs.order_attack(u, target);  // Attack command (6) executed directly
    }
    if (!h.set_active(o, kConcentrateFire, true, frame, target)) return false;
    h.start_active(o, kConcentrateFire);
    slow_target(c, target, class_fields<SlowingFields>(s).speed_decrease);
    sp.applied = 1;
    sp.target = target;
    h.event(AbilityEventKind::EffectOn, kConcentrateFire, o.id, target, frame);
    return true;
}

void update(ClassCall& c) {  // 0x6f5cc0
    if (!c.h.active_state(c.o, kConcentrateFire)) c.h.remove_special(c.o, c.sp, c.frame);
}

void remove(ClassCall& c) {  // 0x6f5d50
    if (c.h.active_state(c.o, kConcentrateFire)) c.h.set_active(c.o, kConcentrateFire, false, c.frame, kNoObject);
    release_target(c);
}

}  // namespace

const ClassRules kConcentrateFireRules{
    .accepts = accepts_paired_unit, .apply = apply, .update = update, .remove = remove, .parse = slowing_parse};

}  // namespace alamo::tactical::abilities
