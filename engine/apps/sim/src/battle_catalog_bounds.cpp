#include "alamo/sim/battle_catalog.hpp"

#ifdef ALAMO_SIM_HAVE_ASSETS
#include "alamo/assets/model.hpp"
#endif
#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_fields.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/tactical/movement/ted_grid.hpp"
#include "alamo/tactical/movement/unit_params.hpp"

namespace alamo::sim {

#ifdef ALAMO_SIM_HAVE_ASSETS
// SPACE_AVOIDANCE §3.2 / §5.3 / §5.4 from the ALO: collision bound = union of the collision-enabled meshes' 0x402 boxes
// through their bones' bind-pose transforms (centre 0, half 1 without one); COLLISIONBOX = the mesh of that name
// (case-insensitive), its box the same way; collision meshes = their submesh triangles in model space (static vertices
// through bind_world[attach bone], skinned vertices are model space already), ALO order, `SHIELD` flagged.
std::unique_ptr<tactical::movement::AvoidModel> BattleCatalog::avoid_from_sim_model(
    const assets::SimModel& m, std::span<const uint32_t> hardpoints) const {
    namespace mv = tactical::movement;
    auto out = std::make_unique<mv::AvoidModel>();
    const auto& bw = m.skeleton.bind_world;
    auto bone = [&bw](uint32_t b) { return b < bw.size() ? bw[b] : assets::Mat3x4::identity(); };
    auto f3 = [](const assets::Float3& v) { return mv::F3{v.x, v.y, v.z}; };
    bool any = false;
    assets::Aabb bound;
    for (const assets::SimModel::Mesh& mi : m.meshes) {
        const assets::Aabb box = assets::transform_aabb(bone(mi.attach_bone), mi.file_bounds);
        const std::string uname = ascii_upper(mi.name);
        if (uname == "COLLISIONBOX" && box.valid()) {
            out->has_collision_box = true;
            out->cbox_c = {(box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f, (box.min.z + box.max.z) * 0.5f};
            out->cbox_h = {(box.max.x - box.min.x) * 0.5f, (box.max.y - box.min.y) * 0.5f, (box.max.z - box.min.z) * 0.5f};
        }
        if (!mi.collision_enabled) continue;
        if (box.valid()) {
            bound = any ? assets::merge(bound, box) : box;
            any = true;
        }
        if (mi.collision_tris.empty()) continue;
        mv::AvoidModel::Mesh mesh;
        mesh.name = uname;
        mesh.shield = mesh.name == "SHIELD";
        mesh.bone_visible = mi.attach_bone >= m.skeleton.visible.size() || m.skeleton.visible[mi.attach_bone] != 0;  // S8 t13 ray set
        mesh.tris.reserve(mi.collision_tris.size());
        mv::F3 lo = f3(mi.collision_tris[0]), hi = lo;
        for (const assets::Float3& q : mi.collision_tris) {
            const mv::F3 p = f3(q);
            mesh.tris.push_back(p);
            if (p.x < lo.x) lo.x = p.x;
            if (p.y < lo.y) lo.y = p.y;
            if (p.z < lo.z) lo.z = p.z;
            if (p.x > hi.x) hi.x = p.x;
            if (p.y > hi.y) hi.y = p.y;
            if (p.z > hi.z) hi.z = p.z;
        }
        mesh.lo = lo;
        mesh.hi = hi;
        out->meshes.push_back(std::move(mesh));
    }
    // 0x375380 attaches hardpoint models before 0x373b50 reads the type's box. The attachments
    // enlarge the bind-pose box, but their triangles do not belong to the parent mesh.
    for (const uint32_t id : hardpoints) {
        if (id >= types_->hardpoint_names().size()) continue;
        const auto hp = hardpoints_.find(ascii_upper(types_->hardpoint_names()[id]));
        if (hp == hardpoints_.end()) continue;
        std::string_view model, socket;
        for (const auto& [key, value] : hp->second) {
            if (key == "MODEL_TO_ATTACH") model = value;
            if (key == "ATTACHMENT_BONE") socket = value;
        }
        if (model.empty() || socket.empty()) continue;
        const int32_t at = m.skeleton.find(socket);
        if (at < 0 || static_cast<size_t>(at) >= bw.size()) continue;
        assets::SimModel part;
        if (!assets::load_sim_model(*files_, model, part)) continue;
        const auto& pose = part.skeleton.bind_world;
        std::optional<assets::Aabb> local;
        for (const auto& mesh : part.meshes) {
            if (!mesh.collision_enabled || !mesh.file_bounds.valid()) continue;
            const auto box = mesh.attach_bone < pose.size() ? assets::transform_aabb(pose[mesh.attach_bone], mesh.file_bounds)
                                                            : mesh.file_bounds;
            local = local ? assets::merge(*local, box) : box;
        }
        if (!local) continue;
        const auto box = assets::transform_aabb(bw[static_cast<size_t>(at)], *local);
        bound = any ? assets::merge(bound, box) : box;
        any = true;
    }
    if (any) {
        out->bound_c = {(bound.min.x + bound.max.x) * 0.5f, (bound.min.y + bound.max.y) * 0.5f, (bound.min.z + bound.max.z) * 0.5f};
        out->bound_h = {(bound.max.x - bound.min.x) * 0.5f, (bound.max.y - bound.min.y) * 0.5f, (bound.max.z - bound.min.z) * 0.5f};
    }
    mv::avoid_enable_lazy_index(*out);  // #109: build BVH / SSE2 ray blocks per mesh on first query
    return out;
}

#endif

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
    const float scale = types_->scale_factor(type);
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
