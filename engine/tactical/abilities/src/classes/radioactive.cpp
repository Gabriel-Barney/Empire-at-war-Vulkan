// Radioactive_Contaminate_Ability (TACTICAL_GAPS §2.3.12): one contamination object at the target point.
#include "class_tools.hpp"
#include "delayed_creation.hpp"

namespace alamo::tactical::abilities {
namespace {

// r3h t01 (CU8K_T02_T06_RE §2 row 0x712727): the throw plays Contaminate_Attack on the user. [port] at the apply, 0xFFFF,
// blend 0, one-shot; the IDLE behaviour follows.
constexpr int32_t kAnimContaminate = 0x70;

bool apply(ClassCall& c, ObjectId target, int32_t) { return creation_apply(c, target, kRadioactiveContaminate, kAnimContaminate); }

}  // namespace

const ClassRules kRadioactiveRules{.accepts = accepts_point, .apply = apply, .update = creation_update, .parse = creation_parse};

}  // namespace alamo::tactical::abilities
