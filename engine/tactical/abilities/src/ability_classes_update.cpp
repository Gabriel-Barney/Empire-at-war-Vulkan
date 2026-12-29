#include "ability_classes_internal.hpp"

namespace alamo::tactical::abilities {

using namespace class_detail;

// ================================================================================================
// update (vf4, at the class interval)
// ================================================================================================

void AbilitySystem::class_update(Obj& o, SpecialState& sp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    if (const ClassRules* rules = class_rules(s.cls)) {
        ClassCall c{*this, o, sp, s, frame};
        if (rules->update) rules->update(c);
        return;
    }
    switch (s.cls) {
        case C::ForceCloak:  // as Stealth (0x592e80)
            if (!o.stealthed) {
                sp.applied = 0;
                return;
            }
            o.stealth_frames = dec_wrap(o.stealth_frames);
            if (o.stealth_frames <= 0) {
                remove_special(o, sp, frame);
                return;
            }
            detect(o, frame);
            refresh_stealth_flag(o, frame);
            return;

        default: return;
    }
}

}  // namespace alamo::tactical::abilities
