#include "alamo/render/particles/particle_bump.hpp"

#include <algorithm>
#include <cmath>

namespace alamo::render::particles {

namespace {

Float3 add(const Float3& a, const Float3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Float3 scale(const Float3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(const Float3& a, const Float3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Float3 cross(const Float3& a, const Float3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Float3 normalized(const Float3& v) {
    const float l = std::sqrt(dot(v, v));
    return l > 1e-12f ? scale(v, 1.0f / l) : Float3{0, 0, 0};
}
float sat(float v) { return std::clamp(v, 0.0f, 1.0f); }

}  // namespace

bool particle_reactive(const EmitterDef& e) {
    if (e.heat) return false;
    const uint32_t m = particle_draw_mode(e);
    return m == kDrawAdditive || (e.weather && m == kDrawAlpha);
}

uint32_t particle_draw_mode(const EmitterDef& e, bool bump) {
    if (e.heat) return kDrawAlpha;  // heat: PrimAlpha (SPEC 0x3B)
    switch (e.blend_mode) {
        case 0: return kDrawOpaque;
        case 1:
        case 4: return kDrawAdditive;
        case 3:
        case 6: return kDrawModulate;
        case 11: return bump ? kDrawBump : kDrawAlpha;
        default: return kDrawAlpha;
    }
}

BumpLight bump_light(const Lighting& l) {
    BumpLight b;
    const float i = l.sun.intensity;
    b.vector = i > 0.0f ? normalized(l.sun.direction) : Float3{0, 0, 0};
    b.diffuse = scale(l.sun.color, i);
    b.specular = scale(l.sun.specular, 2.0f * i);
    b.sph_fill = scene_light_constants(l).sph_fill;
    return b;
}

BumpFrame bump_frame(float rotation, const Float3& right, const Float3& up, const Float3& back) {
    BumpFrame f;
    f.t = add(scale(right, std::cos(rotation)), scale(up, std::sin(rotation)));
    f.n = back;
    f.b = cross(f.n, f.t);
    return f;
}

Float3 bump_tangent(const BumpFrame& f, const Float3& v) { return normalized({dot(v, f.t), dot(v, f.b), dot(v, f.n)}); }

Float3 bump_fill(const BumpLight& l, const Float3& n) {
    const Float3 e = sph_irradiance(l.sph_fill, normalized(n));
    return {sat(e.x), sat(e.y), sat(e.z)};
}

assets::Float4 bump_shade(const assets::Float4& base, const assets::Float4& normal_map, float vertex_alpha, const Float3& light_t,
                          const Float3& half_t, const Float3& fill, const BumpLight& l, bool specular) {
    const Float3 n{normal_map.x * 2.0f - 1.0f, normal_map.y * 2.0f - 1.0f, normal_map.z * 2.0f - 1.0f};
    const float d = sat(dot(n, light_t));
    const Float3 lit = add(scale(l.diffuse, d), fill);
    Float3 rgb{2.0f * base.x * lit.x, 2.0f * base.y * lit.y, 2.0f * base.z * lit.z};
    if (specular) rgb = add(rgb, scale(l.specular, normal_map.w * std::pow(sat(dot(n, half_t)), kBumpSpecularPower)));
    const float a = base.w * vertex_alpha;
    if (!(a > kBumpAlphaRef)) return {rgb.x, rgb.y, rgb.z, 0.0f};
    return {rgb.x, rgb.y, rgb.z, a};
}

}  // namespace alamo::render::particles
