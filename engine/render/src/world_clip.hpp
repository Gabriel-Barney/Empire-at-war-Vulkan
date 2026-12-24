#pragma once

#include <algorithm>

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

// #1956 part of the view in normalized device coordinates. Empty while x0 >= x1.
struct ViewRect {
    float x0 = 1.0f, y0 = 1.0f, x1 = -1.0f, y1 = -1.0f;
    bool empty() const { return x0 >= x1 || y0 >= y1; }
    void add(const ViewRect& r) {
        if (r.empty()) return;
        *this = {std::min(x0, r.x0), std::min(y0, r.y0), std::max(x1, r.x1), std::max(y1, r.y1)};
    }
};

// Where the visible part of a flat box (a water patch) can look into a screen-projected texture: its screen rectangle, grown
// by lookup_offset / w on each side (w = its nearest clip w). Not clamped to the view.
inline ViewRect lookup_rect(const Mat4& vp, const assets::Aabb& b, float lookup_offset) {
    constexpr float kGuard = 1.01f;  // rounding at the view's edge must not lose a pixel
    constexpr float planes[5][4] = {{1, 0, 0, kGuard}, {-1, 0, 0, kGuard}, {0, 1, 0, kGuard}, {0, -1, 0, kGuard}, {0, 0, 1, 0}};
    Float4 poly[9], next[9];
    int n = 4;
    for (int i = 0; i < 4; ++i) poly[i] = vp * Float4{i == 1 || i == 2 ? b.max.x : b.min.x, i >= 2 ? b.max.y : b.min.y, b.max.z, 1.0f};
    for (const auto& p : planes) {
        auto dist = [&](const Float4& v) { return p[0] * v.x + p[1] * v.y + p[2] * v.z + p[3] * v.w; };
        int m = 0;
        for (int i = 0; i < n; ++i) {
            const Float4 &a = poly[i], &c = poly[(i + 1) % n];
            const float da = dist(a), dc = dist(c);
            if (da >= 0.0f) next[m++] = a;
            if ((da >= 0.0f) != (dc >= 0.0f)) {
                const float t = da / (da - dc);
                next[m++] = {a.x + t * (c.x - a.x), a.y + t * (c.y - a.y), a.z + t * (c.z - a.z), a.w + t * (c.w - a.w)};
            }
        }
        n = m;
        std::copy(next, next + n, poly);
    }
    ViewRect r;
    if (n < 3) return r;
    float w = poly[0].w;
    for (int i = 0; i < n; ++i) w = std::min(w, poly[i].w);
    if (w <= 0.0f) return {-1.0f, -1.0f, 1.0f, 1.0f};
    r = {1e30f, 1e30f, -1e30f, -1e30f};
    for (int i = 0; i < n; ++i) {
        const float x = poly[i].x / poly[i].w, y = poly[i].y / poly[i].w;
        r = {std::min(r.x0, x), std::min(r.y0, y), std::max(r.x1, x), std::max(r.y1, y)};
    }
    const float grow = lookup_offset / w;
    return {r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow};
}

// The view-projection whose frustum is only `r` of the frustum of `vp`, for culling.
inline Mat4 crop_to(const Mat4& vp, const ViewRect& r) {
    Mat4 crop;
    crop.m[0][0] = 2.0f / (r.x1 - r.x0);
    crop.m[0][3] = -(r.x1 + r.x0) / (r.x1 - r.x0);
    crop.m[1][1] = 2.0f / (r.y1 - r.y0);
    crop.m[1][3] = -(r.y1 + r.y0) / (r.y1 - r.y0);
    return crop * vp;
}

// Invalid decoration bounds mean always draw. Terrain and water have no such sentinel.
inline bool decoration_outside(const Mat4& vp, const assets::Aabb& b) {
    return b.valid() && patch_outside(vp, b);
}

}  // namespace alamo::render::detail
