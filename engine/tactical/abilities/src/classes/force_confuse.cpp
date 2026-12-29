// Force_Confuse_Ability (TACTICAL_GAPS §2.3.7): the wave confuses its victims (the CONFUSE behaviour, two synced draws each).
#include "force_confuse.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    return wave_apply(c, target, class_fields<ForceConfuseFields>(c.s).wave, kForceConfuse, nullptr);
}

void strike(ClassCall& c, ObjectId victim) {
    if (AbilityObject* v = c.h.obj(victim)) c.h.confuse(*v, class_fields<ForceConfuseFields>(c.s).confuse_secs, c.frame);
}

void update(ClassCall& c) { wave_step<strike>(c, class_fields<ForceConfuseFields>(c.s).wave); }

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = ForceConfuseFields{{p.wave_range(), p.travel_time()}, p.wave_time()};
}

}  // namespace

const ClassRules kForceConfuseRules{.accepts = wave_accepts, .apply = apply, .update = update, .parse = parse};

}  // namespace alamo::tactical::abilities
