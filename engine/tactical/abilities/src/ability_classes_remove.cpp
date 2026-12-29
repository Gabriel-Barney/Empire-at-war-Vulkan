#include "ability_classes_internal.hpp"

namespace alamo::tactical::abilities {

using namespace class_detail;

// ================================================================================================
// remove (vf31)
// ================================================================================================

void AbilitySystem::class_remove(Obj& o, SpecialState& sp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    if (const ClassRules* rules = class_rules(s.cls)) {
        ClassCall c{*this, o, sp, s, frame};
        if (rules->remove) rules->remove(c);
        else clear_effect(sp);
        return;
    }
    switch (s.cls) {
        case C::ForceCloak:
            if (o.stealthed) break_stealth(o, frame);
            break;
        default: break;
    }
    clear_effect(sp);
}

}  // namespace alamo::tactical::abilities
