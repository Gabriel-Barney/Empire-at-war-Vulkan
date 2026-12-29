// Ion_Cannon_Shot_Attack_Ability (3.3): one volley of the ion projectile.
#include "../class_rules.hpp"
#include "aimed_shot.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t hp) { return aimed_shot_apply(c, AimedShot::Ion, target, hp); }
void update(ClassCall& c) { aimed_shot_update(c, AimedShot::Ion); }
void remove(ClassCall& c) { aimed_shot_remove(c, AimedShot::Ion); }

}  // namespace

const ClassRules kIonCannonShotRules{.accepts = accepts_paired_unit, .apply = apply, .update = update, .remove = remove};

}  // namespace alamo::tactical::abilities
