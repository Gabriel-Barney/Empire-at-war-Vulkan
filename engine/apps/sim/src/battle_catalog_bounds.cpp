#include "alamo/sim/battle_catalog.hpp"

#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/tactical/movement/ted_grid.hpp"
#include "alamo/tactical/movement/unit_params.hpp"

namespace alamo::sim {

// #1480, #1658: 0x397780 uses the scaled soft radius, obstacle radius or model half extent.
// Preserve the collision-class fallback for fixtures without tags or art.
float BattleCatalog::space_unit_radius(uint32_t type) const {
    tactical::movement::SpaceObstacleHooks hooks;
    hooks.model_half_extents = [this](uint32_t t, float& x, float& y) { return space_model_half_extents(t, x, y); };
    const float r = tactical::movement::space_type_radius(*types_, type, &hooks);
    return r > 0.0f ? r : tactical::movement::unit_radius_from_type(*types_, type);
}

bool BattleCatalog::space_model_half_extents(uint32_t type, float& half_x, float& half_y) const {
    const tactical::movement::AvoidModel* m = avoid_model(type, true);
    if (!m) return false;
    half_x = m->bound_h.x;
    half_y = m->bound_h.y;
    return true;
}

bool BattleCatalog::model_half_extents(uint32_t type, float& half_x, float& half_y, float& height_z) const {
    const ModelInfo* m = model_info(type, false, true);
    if (!m || !m->has_bounds) return false;
    half_x = 0.5f * (m->max[0] - m->min[0]);  // [M] half of the box size (the stamp centres it on the object)
    half_y = 0.5f * (m->max[1] - m->min[1]);
    height_z = m->max[2] - m->min[2];
    return true;
}

}  // namespace alamo::sim
