// Lucky_Shot_Attack_Ability (3.4): one hit with the unit ability's damage factor.
#include "../class_rules.hpp"
#include "aimed_shot.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t hp) { return aimed_shot_apply(c, AimedShot::Lucky, target, hp); }
void update(ClassCall& c) { aimed_shot_update(c, AimedShot::Lucky); }
void remove(ClassCall& c) { aimed_shot_remove(c, AimedShot::Lucky); }

}  // namespace

const ClassRules kLuckyShotRules{.accepts = accepts_paired_unit, .apply = apply, .update = update, .remove = remove};

}  // namespace alamo::tactical::abilities
