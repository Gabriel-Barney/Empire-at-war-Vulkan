#include "ability_classes_internal.hpp"

namespace alamo::tactical::abilities {

using namespace class_detail;

// ================================================================================================
// apply (vf30)
// ================================================================================================

bool AbilitySystem::class_apply(Obj& o, SpecialState& sp, ObjectId target, int32_t hp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    if (const ClassRules* rules = class_rules(s.cls)) {
        ClassCall c{*this, o, sp, s, frame};
        return rules->apply && rules->apply(c, target, hp);
    }
    const uint32_t fps = cfg_.fps;
    switch (s.cls) {
        case C::ForceCloak: {  // stealth as Stealth_Ability with unit ability 54's Expiration_Seconds; cancels Earthquake
            for (SpecialState& q : o.specials)
                if (q.applied && data_->specials[q.desc].cls == C::Earthquake) class_remove(o, q, frame);
            if (!sp.trigger) sp.trigger = kForceCloak;
            const UnitAbilityRecord* r = record_of(o, kForceCloak);
            const float e = r ? r->expiration_seconds : 0.0f;
            float f = 1.0f + player_reduce(o.owner, static_cast<uint8_t>(PlayerList::StealthDuration));
            if (f <= 0.0f) f = 1.0f;
            o.stealth_frames = trunc_i32(static_cast<float>(fps) * f * e);
            o.stealthed = 1;
            o.last_detected = 0;
            if (o.combat_unit) combat_->clear_targets(o.id);
            sp.applied = 1;
            sp.target = o.id;
            refresh_stealth_flag(o, frame);
            event(AbilityEventKind::StealthOn, kForceCloak, o.id, kNoObject, frame);
            return true;
        }

        default: return false;
    }
}

}  // namespace alamo::tactical::abilities
