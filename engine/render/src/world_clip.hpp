#pragma once

#include "alamo/render/camera.hpp"

namespace alamo::render::detail {

// Reject only when all corners fail the same plane. Vulkan clip depth runs from 0 to w.
inline bool patch_outside(const Mat4& vp, const assets::Aabb& b) {
    int out[6] = {0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 8; ++i) {
        const Float4 p{(i & 1) ? b.max.x : b.min.x, (i & 2) ? b.max.y : b.min.y, (i & 4) ? b.max.z : b.min.z, 1.0f};
        const Float4 c = vp * p;
        out[0] += c.x < -c.w;
        out[1] += c.x > c.w;
        out[2] += c.y < -c.w;
        out[3] += c.y > c.w;
        out[4] += c.z < 0.0f;
        out[5] += c.z > c.w;
    }
    for (int k = 0; k < 6; ++k)
        if (out[k] == 8) return true;
    return false;
}

// Invalid decoration bounds mean always draw. Terrain and water have no such sentinel.
inline bool decoration_outside(const Mat4& vp, const assets::Aabb& b) {
    return b.valid() && patch_outside(vp, b);
}

}  // namespace alamo::render::detail
