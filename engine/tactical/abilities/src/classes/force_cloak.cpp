// Force_Cloak_Ability: stealth for unit ability 54's Expiration_Seconds; it cancels the user's Earthquake.
#include "../class_rules.hpp"
#include "class_tools.hpp"
#include "stealth.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId, int32_t) {
    for (SpecialState& q : c.o.specials)  // no Ended event for it
        if (q.applied && c.h.desc(q).cls == SpecialClass::Earthquake) {
            ClassCall quake{c.h, c.o, q, c.h.desc(q), c.frame};
            end_effect(quake);
        }
    if (!c.sp.trigger) c.sp.trigger = kForceCloak;
    begin_stealth(c, kForceCloak);
    return true;
}

}  // namespace

const ClassRules kForceCloakRules{.accepts = accepts_self, .apply = apply, .update = stealth_update, .remove = stealth_remove};

}  // namespace alamo::tactical::abilities
