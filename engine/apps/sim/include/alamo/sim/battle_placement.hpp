#pragma once

#include <cstdint>
#include <functional>
#include <span>

#include "alamo/sim/reinforcement.hpp"

namespace alamo::galactic {
struct ConflictRules;
}
namespace alamo::objects {
class GameObjectTypes;
}

namespace alamo::sim {

class BattleCatalog;

// The half extents 0x371be0 of a type with the model of the battle's mode (TACTICAL_COMBAT §5.4.6 item 1, the rule of
// movement::clearance_half_extents). [port] A named model that does not load, or no catalog: per axis the custom extent,
// else 0.
void type_half_extents(const objects::GameObjectTypes& types, const BattleCatalog* catalog, uint32_t type, bool space, float& hx, float& hy);
// 0x371d20: with Custom_Hard_XExtent_Deployed > 0, x = it x Scale_Factor and y = Custom_Hard_YExtent_Deployed x
// Scale_Factor (also when <= 0); else hx / hy stay (the y test reads the x field).
void replace_deployed_extents(const objects::GameObjectTypes& types, uint32_t type, float& hx, float& hy);
// The drop shape of a company type (its Company_Units in list order, or the type itself), type_half_extents with the land
// model, and the same with the deployed pair (a1i t05, A1_READINGS §35.4 item 1).
LandDropShape land_drop_shape(const objects::GameObjectTypes& types, const BattleCatalog* catalog, const galactic::ConflictRules& rules,
                              uint32_t company_type);
void drop_half_extents(const objects::GameObjectTypes& types, const BattleCatalog* catalog, uint32_t type, float& hx, float& hy);
void drop_deployed_extents(const objects::GameObjectTypes& types, const BattleCatalog* catalog, uint32_t type, float& hx, float& hy);
// a1i t05 (A1_READINGS §35.4 item 4): Find_Free_Placement 0x2a9670 in the plane. `local` = the placed type's model box
// (model space, no Scale_Factor [M]); step = 1.2 x its larger x / y span. Rings r = 0, step, 2 step, ... while r <
// `radius`, per ring the angles 0, 22.5, ..., 360 degrees inclusive (r = 0 tested once): the first Q = P + r (cos a, sin a)
// whose box Q + local overlaps no blocker in x and y (touching boxes do not overlap [M]) -> (out_x, out_y), true. None ->
// false (the caller 0x2bf2d0 then uses P). A zero step tests r = 0 only.
struct FreePlacementBox {
    float min_x = 0.0f, min_y = 0.0f, max_x = 0.0f, max_y = 0.0f;
};
// q6 (OBJECT_SCRIPTS §10.4 step 5): `start_deg` turns the ring angles (start, start + 22.5, ..., start + 360); `accept`
// (land: the candidate's cell is pure Clear) must also pass for a candidate to be taken.
bool find_free_placement(float px, float py, const FreePlacementBox& local, std::span<const FreePlacementBox> blockers, float radius,
                         float& out_x, float& out_y, float start_deg = 0.0f,
                         const std::function<bool(float x, float y)>& accept = {});
// ---- end a1g t04 follow-up ----

}  // namespace alamo::sim
