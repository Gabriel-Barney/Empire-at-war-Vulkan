#pragma once
// Shared battle implementation helpers.
#include "tactical_battle_common.hpp"
#include "alamo/core/sim_crc.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>

#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/map_spawn.hpp"
#include "alamo/tactical/movement/land_path.hpp"  // zone_connected (the staging search)
#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/tactical/movement/ted_grid.hpp"
#include "alamo/tactical/movement/special_locomotors.hpp"
#include "alamo/tactical/movement/unit_params.hpp"
#include "alamo/tactical/services/stream_rng.hpp"  // #128: the services' counter-based streams
#include <map>
#include <utility>

#include "alamo/sim/sim_anim.hpp"

namespace alamo::sim {

using galactic::kNoPlayer;

namespace bo3split {

inline constexpr objects::BehaviorTypeId kDamageTrackingBehavior = 0x3E;  // DAMAGE_TRACKING (serviced, interval 30)
inline constexpr objects::BehaviorTypeId kWallBehavior = 0x17;            // WALL (EmpireWall stamp bit)
inline constexpr uint32_t kDamageTrackingInterval = 30;
inline constexpr uint32_t kNoContainer = 0xFFFFFFFFu;
Vec3 offset_facing(float ox, float oy);

inline tactical::Vec3 tv(Vec3 v) { return tactical::Vec3{v.x, v.y, v.z}; }
Vec3 sv(tactical::Vec3 v);

// S8 t09 / t13 (MOVEMENT §1.3): the LAND_OBSTACLE stamper's model hooks, one source for map placements and run-time objects:
// the model bounding box (BattleCatalog::model_half_extents) and the Fine_Tune_Occupied_Passability ray against the type's
// Land_Model_Name collision data (BattleCatalog::avoid_model(type, false)). Ray model: no model files in this run (pure
// headless) -> Unknown, untrimmed [port]; an empty Land_Model_Name -> None (the footprint rules for a type without a land
// model); a model that loads -> Model, even without collision meshes (then no sample is hit: retail's ray query
// hits only collision-flagged meshes); a named model that does not load -> Unknown [port]. The ray (vf +0x80 mode
// 0 mask 1: mv::avoid_ray_any) is the segment (x, y, -1000) -> (x, y, +1000) against the collision-flagged meshes whose bone
// is visible, through the model placed by space_avoid's transform (position, yaw, scale). Const data.
inline mv::MapStampHooks land_stamp_hooks(const BattleCatalog* cat) {
    mv::MapStampHooks hooks;
    hooks.model_half_extents = [cat](uint32_t ty, float& hx, float& hy, float& hz) { return cat->model_half_extents(ty, hx, hy, hz); };
    hooks.ray_model = [cat](uint32_t ty) {
        if (!cat->files() || ty >= cat->types().size()) return mv::StampRayModel::Unknown;
        if (!cat->types().has_model(ty, objects::ModeKind::Land)) return mv::StampRayModel::None;
        return cat->avoid_model(ty, false) ? mv::StampRayModel::Model : mv::StampRayModel::Unknown;
    };
    hooks.mesh_ray_hit = [cat](uint32_t ty, const mv::StampPose& pose, mv::V2 xy) {
        const mv::AvoidModel* m = cat->avoid_model(ty, false);
        if (!m) return true;
        mv::AvoidObstacle o;
        o.pos = {pose.position.x, pose.position.y, pose.z};
        o.facing = mv::dir_from_deg(pose.yaw_deg);
        o.scale = pose.scale;
        o.model = m;
        mv::avoid_place(o);
        return mv::avoid_ray_any(o, {xy.x, xy.y, -1000.0f}, {xy.x, xy.y, 1000.0f});
    };
    return hooks;
}

}  // namespace
using namespace bo3split;

namespace bo3split {
// Live, non-retreated battle units of `player` from `ids` (selection order, first occurrence).
template <class UnitT, class Lookup>
std::vector<const UnitT*> owned_units(const objects::ObjectStore& store, uint8_t player, std::span<const objects::ObjectId> ids,
                                      Lookup&& lookup, bool need_movable) {
    std::vector<const UnitT*> out;
    for (const objects::ObjectId id : ids) {
        const UnitT* u = lookup(id);
        if (!u || !u->alive || u->retreated || store.owner(u->h) != static_cast<int32_t>(player)) continue;
        if (need_movable && !u->movable) continue;
        if (std::find(out.begin(), out.end(), u) == out.end()) out.push_back(u);
    }
    return out;
}
}  // namespace
using namespace bo3split;
// ---- end P host ----

// ---- a1g t04 follow-up: land company drop layout (TACTICAL_GAPS §4.2.1) ----
namespace bo3split {
using Off2 = std::array<float, 2>;
float drop_yaw_of(float x, float y);
Off2 drop_rotate(float deg, float x, float y);
bool drop_grid(float a, float b, uint32_t n, std::vector<Off2>& out, float& bx, float& by);
void drop_team(float ex, float ey, float g, uint32_t s, std::vector<Off2>& out, float& bx, float& by);
bool drop_token_is(std::string_view list, std::string_view token);
}  // namespace
using namespace bo3split;

// ---- S7 fighter host (legacy docs/re/FIGHTER_FLYING.md §2-§5) -------------------------------------------------------------------------

namespace bo3split {
std::vector<mv::F3> squadron_offsets(const objects::GameObjectTypes& types, uint32_t type);
// [port] For missing Squadron_Offsets, keep the line abreast fallback in team index order.
inline mv::F3 fighter_slot(size_t n) {
    if (n == 0) return {};
    const float k = static_cast<float>((n + 1) / 2) * 40.0f;
    return {0.0f, (n % 2 == 1) ? k : -k, 0.0f};
}
}  // namespace
using namespace bo3split;
}  // namespace alamo::sim
