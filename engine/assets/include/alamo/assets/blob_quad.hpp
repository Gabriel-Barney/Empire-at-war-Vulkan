#pragma once

#include <cstring>
#include <memory>
#include <utility>

#include "alamo/assets/model.hpp"

namespace alamo::assets {

// Unit XY quad for space blobs. Each effect supplies its material and instance transform.
inline std::shared_ptr<ModelAsset> blob_quad(std::string name) {
    auto m = std::make_shared<ModelAsset>();
    m->name = std::move(name);
    Skeleton& sk = m->skeleton;
    sk.names = {"ROOT"};
    sk.parents = {-1};
    sk.visible = {1};
    sk.billboard_mode = {0};
    sk.bind_local = {Mat3x4{}};
    sk.finalize();
    MeshInfo mi;
    mi.name = "BLOB";
    mi.attach_bone = 0;
    mi.first_submesh = 0;
    mi.submesh_count = 1;
    m->meshes.push_back(mi);
    Submesh sm;
    sm.mesh = 0;
    sm.vertex_format = "alD3dVertNU2";
    sm.layout = VertexLayout::Static;
    sm.attach_bone = 0;
    // Counter-clockwise seen from +Z (the renderer's outward winding, as render::debug_box_model).
    const float xs[4] = {-1, 1, 1, -1}, ys[4] = {-1, -1, 1, 1};
    sm.vertex_count = 4;
    sm.vertices.resize(4 * sizeof(StaticVertex));
    for (int k = 0; k < 4; ++k) {
        StaticVertex v{};
        v.position[0] = xs[k];
        v.position[1] = ys[k];
        v.position[2] = 0.0f;
        v.normal[2] = 1.0f;
        v.tangent[0] = 1.0f;
        v.binormal[1] = 1.0f;
        v.uv0[0] = 0.5f * (xs[k] + 1.0f);
        v.uv0[1] = 0.5f * (1.0f - ys[k]);
        v.color[0] = v.color[1] = v.color[2] = v.color[3] = 255;
        std::memcpy(sm.vertices.data() + static_cast<size_t>(k) * sizeof v, &v, sizeof v);
    }
    const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
    sm.index_type = IndexType::U16;
    sm.index_count = 6;
    sm.indices.resize(sizeof idx);
    std::memcpy(sm.indices.data(), idx, sizeof idx);
    sm.bounds = {{-1, -1, 0}, {1, 1, 0}};
    sm.sphere = {{0, 0, 0}, 1.4142136f};
    m->submeshes.push_back(std::move(sm));
    m->bounds = {{-1, -1, 0}, {1, 1, 0}};
    m->sphere = {{0, 0, 0}, 1.4142136f};
    return m;
}

}  // namespace alamo::assets
