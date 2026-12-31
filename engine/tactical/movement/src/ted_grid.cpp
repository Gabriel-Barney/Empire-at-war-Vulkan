#include "alamo/tactical/movement/ted_grid.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>

#include "alamo/objects/game_object_types.hpp"

namespace alamo::tactical::movement {

namespace {

constexpr objects::BehaviorTypeId kLandObstacle = 0x14;
constexpr objects::BehaviorTypeId kWall = 0x17;
constexpr objects::BehaviorTypeId kSpaceObstacle = 0x4C;

// type CRC (name_crc of the upper-cased name) -> first definition. Lookup only.
std::unordered_map<uint32_t, uint32_t> crc_index(const objects::GameObjectTypes& types) {
    std::unordered_map<uint32_t, uint32_t> m;
    const auto& tc = types.raw().types();
    for (uint32_t t = 0; t < tc.size(); ++t) m.emplace(tc.name_crc[t], t);
    return m;
}

}  // namespace

PassabilityGrid grid_from_map(const terrain::MapData& map) {
    PassabilityGrid g;
    const uint32_t w = map.terrain.width, h = map.terrain.height;
    g.init(w, h);
    if (w == 0 || h == 0) return g;
    if (map.passability_present && map.passability.size() == static_cast<size_t>(w) * h) {
        g.set_base(map.passability);
    } else if (map.legacy_passability.size() == static_cast<size_t>(w) * h) {
        // Legacy 0x104 (the world reader 0x3b8cd0 [H], #334): one byte per cell, x outer and y from h - 1 down to 0; 0 ->
        // Clear, 1 -> Steep, 2 -> Obstacle, anything else -> 0xFFFFFFFF, set as the cell's base bits (0x59f4b0).
        std::vector<uint32_t> v(static_cast<size_t>(w) * h, kPassClear);
        for (uint32_t x = 0; x < w; ++x) {
            for (uint32_t i = 0; i < h; ++i) {  // i: the i-th byte of column x = row h - 1 - i
                const uint8_t b = map.legacy_passability[static_cast<size_t>(x) * h + i];
                constexpr uint32_t kLegacyBits[3] = {kPassClear, kPassSteep, kPassObstacle};
                v[static_cast<size_t>(h - 1 - i) * w + x] = b < 3 ? kLegacyBits[b] : 0xFFFFFFFFu;  // every bit
            }
        }
        g.set_base(v);
    }
    float mn[2], mx[2];
    if (map.playable.present && map.playable.has_box && map.playable_box(mn, mx)) g.set_playable_box({mn[0], mn[1]}, {mx[0], mx[1]});
    if (map.terrain.header.water_type != terrain::WaterType::None) g.set_water_height(map.terrain.header.water_height);
    return g;
}

uint32_t land_obstacle_footprint_type(const objects::GameObjectTypes& types, uint32_t t) {
    if (t >= types.size()) return t;
    const objects::TypeIndex proxy = types.get(t, objects::tags::Obstacle_Proxy_Type);
    return proxy < types.size() ? proxy : t;
}

uint32_t land_obstacle_bits(uint32_t override_bits, bool land_obstacle, bool wall) {
    // S8 t13 (MOVEMENT §1.3 "proxy bits", 0x397350 / 0x4c36b0): each of the object's OWN behaviours yields the type's
    // OverridePassability when non-zero, else its default (LAND_OBSTACLE Obstacle 4, WALL EmpireWall 0x10, others 0).
    if (override_bits != 0) return override_bits & 0x1FFu;
    return (land_obstacle ? kPassObstacle : 0u) | (wall ? kPassEmpireWall : 0u);
}

bool land_obstacle_footprint(const objects::GameObjectTypes& types, uint32_t t, V2 position, float yaw_deg, float terrain_z,
                             const MapStampHooks* hooks, ObstacleFootprint& out) {
    if (t >= types.size()) return false;
    // S8 t09 (MOVEMENT §1.3): Obstacle_Proxy_Type replaces the type for the sizes, offsets, model box and Fine_Tune byte.
    const uint32_t f = land_obstacle_footprint_type(types, t);
    const bool proxied = f != t;
    const float w = types.get(f, objects::tags::Obstacle_Width), hgt = types.get(f, objects::tags::Obstacle_Height);
    const float xo = types.get(f, objects::tags::Obstacle_X_Offset), yo = types.get(f, objects::tags::Obstacle_Y_Offset);
    const float scale = types.scale_factor(f);
    const bool fine = types.get(f, objects::tags::Fine_Tune_Occupied_Passability);
    const StampRayModel rm = hooks && hooks->ray_model ? hooks->ray_model(f) : StampRayModel::Unknown;
    // S8 t13 (§1.3 "A type without Land_Model_Name"): fine-tune on, no proxy, no land model -> the stamper returns before
    // its loop and "stamped" stays clear (retried every service; the port's model data is const: never stamped).
    if (fine && rm == StampRayModel::None && !proxied) return false;
    // OI tactical: model-bbox footprint (§1.3). Each size getter (0x372d80 ... 0x372f60 [H]) uses its XML value when it
    // is non-zero, else the model box (0 without a model). The rectangle's x runs along the object's yaw, which is the
    // model's y (nose -Y): width and x offset come from the box's half y, height and y offset from its half x.
    float hx = 0.0f, hy = 0.0f, hz = 0.0f;
    const bool have_model = hooks && hooks->model_half_extents && hooks->model_half_extents(f, hx, hy, hz);
    if (!have_model) {
        hx = hy = hz = 0.0f;
        // [port] no model data in this run (Unknown): without both XML sizes there is no footprint (NoFootprint). A type
        // known to have no land model (None: fine-tune off, or a proxy) gets its explicit rectangle or zero samples.
        if (rm != StampRayModel::None && (w == 0.0f || hgt == 0.0f)) return false;
    }
    const float ax = std::fabs(hx) * scale, ay = std::fabs(hy) * scale;
    // Fine_Tune_Occupied_Passability: the ray model decides (header).
    std::function<bool(V2)> fine_tune;
    if (fine && rm == StampRayModel::Model && hooks->mesh_ray_hit) {
        StampPose pose;
        pose.position = position;
        pose.z = terrain_z;
        pose.yaw_deg = yaw_deg;
        pose.scale = scale;
        fine_tune = [ray = hooks->mesh_ray_hit, f, pose](V2 xy) { return ray(f, pose, xy); };
    }
    out = ObstacleFootprint{};
    out.position = position;
    out.yaw_deg = yaw_deg;
    out.width = w != 0.0f ? w : 2.0f * ay;
    out.height = hgt != 0.0f ? hgt : 2.0f * ax;
    out.x_offset = xo != 0.0f ? xo : -ay;
    out.y_offset = yo != 0.0f ? yo : -ax;
    // The bits come from the object's own type / behaviours, never from the proxy (hosts with live behaviour lists
    // recompute them with land_obstacle_bits).
    out.bits = land_obstacle_bits(static_cast<uint32_t>(types.get(t, objects::tags::OverridePassability)), true,
                                  types.has_behavior(t, objects::BehaviorSet::Union, kWall));
    out.terrain_z = terrain_z;
    // Vertical height = model bbox z x scale; unknown model height: treat as tall (always stamps).
    out.obstacle_height = have_model ? std::fabs(hz) * scale : 1.0e6f;
    out.fine_tune = std::move(fine_tune);
    return true;
}

uint32_t stamp_map_obstacles(PassabilityGrid& grid, const terrain::MapData& map, const objects::GameObjectTypes& types,
                             const MapStampHooks* hooks, const ParallelFor& pf) {
    const auto idx = crc_index(types);
    std::vector<std::pair<ObjectId, ObstacleFootprint>> list;
    for (size_t i = 0; i < map.objects.size(); ++i) {
        const terrain::ObjectPlacement& o = map.objects[i];
        auto it = idx.find(o.type_crc);
        if (it == idx.end()) continue;
        const uint32_t t = it->second;
        if (!types.has_behavior(t, objects::BehaviorSet::Union, kLandObstacle)) continue;
        ObstacleFootprint fp;
        if (!land_obstacle_footprint(types, t, {o.position[0], o.position[1]}, o.rotation_deg[2], o.position[2], hooks, fp)) continue;
        list.emplace_back(map_stamp_id(i), std::move(fp));
    }
    uint32_t n = 0;
    for (const uint32_t cells : grid.stamp_all(list, pf))
        if (cells > 0) ++n;
    return n;
}

V2 space_obstacle_center(const objects::GameObjectTypes& types, uint32_t t, V2 position, V2 f) {
    // + Space_Obstacle_Offset, x along the facing, y to its left [M: rotation sense].
    if (t >= types.size()) return position;
    const std::array<float, 4> off = types.get(t, objects::tags::Space_Obstacle_Offset);
    return {position.x + off[0] * f.x - off[1] * f.y, position.y + off[0] * f.y + off[1] * f.x};
}

uint32_t space_from_map(SpaceOccupancy& occ, const terrain::MapData& map, const objects::GameObjectTypes* types,
                        const SpaceObstacleHooks* hooks) {
    float mn[2], mx[2];
    if (map.playable_box(mn, mx)) occ.set_box({mn[0], mn[1]}, {mx[0], mx[1]});
    if (!types) return 0;
    const auto idx = crc_index(*types);
    uint32_t n = 0;
    for (size_t i = 0; i < map.objects.size(); ++i) {
        const terrain::ObjectPlacement& o = map.objects[i];
        auto it = idx.find(o.type_crc);
        if (it == idx.end()) continue;
        float r = 0.0f;
        uint32_t bits = 0;
        if (!space_obstacle_footprint(*types, it->second, r, bits, hooks)) continue;
        const V2 facing = dir_from_deg(o.rotation_deg[2]);
        occ.add_static(map_stamp_id(i), space_obstacle_center(*types, it->second, {o.position[0], o.position[1]}, facing), r, bits);
        ++n;
    }
    return n;
}

bool space_obstacle_footprint(const objects::GameObjectTypes& types, uint32_t t, float& radius, uint32_t& bits,
                              const SpaceObstacleHooks* hooks) {
    if (t >= types.size() || !types.has_behavior(t, objects::BehaviorSet::Union, kSpaceObstacle)) return false;
    // [port] no radius tag and no model data: no entry (retail: radius 0 without a model).
    const float r = space_type_radius(types, t, hooks);
    if (!(r > 0.0f)) return false;
    radius = r;
    // 0x6b3b00: an entry has one bit. A field or a storm is not solid, so a ship that does not avoid it flies through.
    if (types.get(t, objects::tags::Is_Asteroid_Field)) bits = kSpaceAsteroid;
    else if (types.get(t, objects::tags::Is_Ion_Storm)) bits = kSpaceIonStorm;
    else if (types.get(t, objects::tags::Is_Nebula)) bits = kSpaceNebula;
    else if (types.get(t, objects::tags::Is_Impassable_Asteroid)) bits = kSpaceImpassableAsteroid;
    else bits = kSpaceStatic;
    return true;
}

float space_type_radius(const objects::GameObjectTypes& types, uint32_t t, const SpaceObstacleHooks* hooks) {
    if (t >= types.size()) return 0.0f;
    float r = types.get(t, objects::tags::Custom_Soft_Footprint_Radius);
    if (!(r > 0.0f)) r = types.get(t, objects::tags::Space_Obstacle_Radius);
    if (!(r > 0.0f)) {
        // S7 t07 (MOVEMENT §2.2, getter 0x373b50): the larger x / y half extent of the space model's collision bound.
        float hx = 0.0f, hy = 0.0f;
        if (!hooks || !hooks->model_half_extents || !hooks->model_half_extents(t, hx, hy)) return 0.0f;
        r = std::max(std::fabs(hx), std::fabs(hy));
        if (!(r > 0.0f)) return 0.0f;
    }
    return r * types.scale_factor(t);
}

}  // namespace alamo::tactical::movement
