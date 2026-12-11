#pragma once

#include <cstring>
#include "alamo/assets/model.hpp"

namespace alamo::test {

// Golden vertex stream of the original selection and jam blobs, counter-clockwise from +Z.
inline bool matches_blob_quad(const assets::ModelAsset& model) {
    constexpr assets::StaticVertex vertices[] = {
        {{-1,-1,0}, {0,0,1}, {0,1}, {1,0,0}, {0,1,0}, {255,255,255,255}, 0},
        {{ 1,-1,0}, {0,0,1}, {1,1}, {1,0,0}, {0,1,0}, {255,255,255,255}, 0},
        {{ 1, 1,0}, {0,0,1}, {1,0}, {1,0,0}, {0,1,0}, {255,255,255,255}, 0},
        {{-1, 1,0}, {0,0,1}, {0,0}, {1,0,0}, {0,1,0}, {255,255,255,255}, 0},
    };
    constexpr uint16_t indices[] = {0, 1, 2, 0, 2, 3};
    if (model.submeshes.size() != 1 || model.meshes.size() != 1 || model.meshes[0].attach_bone != 0) return false;
    const auto& sm = model.submeshes.front();
    return sm.attach_bone == 0 && sm.vertices.size() == sizeof vertices && sm.indices.size() == sizeof indices &&
           std::memcmp(sm.vertices.data(), vertices, sizeof vertices) == 0 &&
           std::memcmp(sm.indices.data(), indices, sizeof indices) == 0 &&
           sm.bounds.min.x == -1 && sm.bounds.min.y == -1 && sm.bounds.max.x == 1 && sm.bounds.max.y == 1 &&
           sm.bounds.min.z == 0 && sm.bounds.max.z == 0 && model.sphere.radius == 1.4142136f;
}

}  // namespace alamo::test
