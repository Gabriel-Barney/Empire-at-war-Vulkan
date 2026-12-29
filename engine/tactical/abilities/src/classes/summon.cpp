// Summon_Ability (TACTICAL_GAPS §2.3.12): one object of Object_Type at the target point.
#include "class_tools.hpp"
#include "delayed_creation.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) { return creation_apply(c, target, kSummon, -1); }

}  // namespace

const ClassRules kSummonRules{.accepts = accepts_point, .apply = apply, .update = creation_update, .parse = creation_parse};

}  // namespace alamo::tactical::abilities
