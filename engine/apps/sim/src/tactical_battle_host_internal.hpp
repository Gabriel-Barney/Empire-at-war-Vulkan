#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/data/values.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/terrain/chunk.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/map_spawn.hpp"
#ifdef ALAMO_SIM_HAVE_ANIM
#include "alamo/sim/sim_anim.hpp"
#endif
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
#include "alamo/ai/tactical/threat_grid.hpp"
#endif
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/tactical/movement/special_locomotors.hpp"
#include "alamo/tactical/movement/ted_grid.hpp"
#include "alamo/tactical/movement/unit_params.hpp"

namespace alamo::sim {

namespace tc = alamo::tactical::combat;
namespace mv = alamo::tactical::movement;
namespace cmd = alamo::commands;
namespace ta = alamo::tactical::abilities;

namespace bo3split {

inline bool iequal_trim(std::string_view a, std::string_view b) { return ascii_iequals(ascii_trim(a), ascii_trim(b)); }

inline objects::BehaviorTypeId pad_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("TACTICAL_BUILD_OBJECTS");
    return id;
}
inline objects::BehaviorTypeId uc_behavior() {
    static const objects::BehaviorTypeId id = objects::behavior_type_id("TACTICAL_UNDER_CONSTRUCTION");
    return id;
}

enum MarkerKind : uint8_t { kMkOther = 0, kMkStation, kMkOrbital, kMkInBase, kMkOutBase, kMkDefend, kMkAttack, kMkDeathStar };

}  // namespace bo3split

}  // namespace alamo::sim
