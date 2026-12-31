// Tractor_Beam_Attack_Ability (3.2): the target is slowed while the beam holds it.
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"
#include "slowing_beam.hpp"

namespace alamo::tactical::abilities {
namespace {

bool accepts(const ClassHost& h, const AbilityObject& o, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame) {
    const combat::CombatSystem& cs = h.combat();
    if (!accepts_paired_unit(h, o, s, target, frame)) return false;  // 0x710540
    if ((cs.flags(target) & combat::kUnitLocomotorBusy) || !h.can(o, kTractorBeam, false, true, frame)) return false;
    const AbilityObject* t = h.obj(target);
    return !t || (!t->locomotor_busy && !h.in_nebula_lockout(*t, frame));
}

bool apply(ClassCall& c, ObjectId target, int32_t) {  // 0x710130 [H]
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.in_range(o, s, target)) return false;
    if (sp.applied) h.remove_special(o, sp, frame);
    if (!h.set_active(o, kTractorBeam, true, frame, target)) return false;
    float decrease = class_fields<SlowingFields>(s).speed_decrease;
    const AbilityObject* t = h.obj(target);
    const combat::UnitDesc& td = h.combat().data().units[h.combat().desc_index(target)];
    if ((td.category_mask & h.config().corvette_category) && !(t && h.desc(*t).hero)) decrease = decrease * 2.0f;  // corvettes x2
    slow_target(c, target, decrease);
    sp.applied = 1;
    sp.target = target;
    sp.hp = -1;
    h.event(AbilityEventKind::EffectOn, kTractorBeam, o.id, target, frame);
    return true;
}

void update(ClassCall& c) {  // 0x710710
    if (!still_on_target(c, kTractorBeam)) {
        c.h.remove_special(c.o, c.sp, c.frame);
    } else if (AbilityObject* t = c.h.obj(c.sp.target)) {
        t->tractored = 1;
    }
}

void remove(ClassCall& c) {  // 0x710880
    auto& [h, o, sp, s, frame] = c;
    h.set_active(o, kTractorBeam, false, frame, kNoObject);
    release_target(c);
    if (AbilityObject* t = h.obj(sp.target)) t->tractored = 0;
    h.deactivate_early(o, kTractorBeam, frame);
}

}  // namespace

const ClassRules kTractorBeamRules{.accepts = accepts, .apply = apply, .update = update, .remove = remove, .parse = slowing_parse};

}  // namespace alamo::tactical::abilities
