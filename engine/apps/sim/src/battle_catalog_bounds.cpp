#include "alamo/sim/battle_catalog.hpp"

#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_fields.hpp"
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

int32_t BattleCatalog::ModelInfo::find(std::string_view bone) const {
    const std::string_view key = ascii_trim(bone);
    for (size_t i = 0; i < bones.size(); ++i)
        if (ascii_iequals(bones[i], key)) return static_cast<int32_t>(i);
    return -1;
}

bool BattleCatalog::ModelInfo::carries(int32_t root, int32_t bone) const {
    if (root < 0) return false;
    while (bone > root) bone = bone_parent[static_cast<size_t>(bone)];  // a parent comes before its children
    return bone == root;
}

bool BattleCatalog::turret_mount(uint32_t type, bool space, tactical::combat::TurretMount& out) const {
    const ModelInfo* m = model_info(type, space);
    const int32_t b = m ? m->find(types_->get(type, objects::tags::Turret_Bone_Name)) : -1;
    out.missing = m && b < 0;
    if (b < 0) return false;
    // ALO model space (nose -Y, left +X, up +Z) -> the combat unit-local frame, as target_bones.
    float scale = types_->columns().scale_factor[type];
    if (!(scale > 0.0f)) scale = 1.0f;
    const auto& p = m->bone_pos[static_cast<size_t>(b)];
    const auto& r = m->bone_rot[static_cast<size_t>(b)];
    out.pivot = tactical::Vec3{-p[1] * scale, p[0] * scale, p[2] * scale};
    const float l2 = r[2] * r[2] + r[5] * r[5] + r[8] * r[8];
    if (l2 > 1e-12f) {
        const float inv = 1.0f / dmath::sqrt(l2);
        out.axis = tactical::Vec3{-r[5] * inv, r[2] * inv, r[8] * inv};
    }
    return true;
}

}  // namespace alamo::sim
