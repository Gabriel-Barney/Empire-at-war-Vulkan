// alamo_render_particles - blend mode 11 (Engine\PrimParticleBumpAlpha), the lit bump particle (#313).
//
// Retail (legacy docs/shaders decompiled/eaw/PRIMPARTICLEBUMPALPHA, StarWarsG.exe x64) [H]:
//   * vertex colour: for mode 11 the particle vertex writers (0x162c60 sprites, 0x170130 chains) replace the colour's RGB
//     with an entry of a 256-step table (0x16b3d0: R = (cos a + 1) 127.5, G = (sin a + 1) 127.5, B = 0x7F, a = i 2 pi / 256)
//     picked by the particle's rotation; alpha stays the particle alpha. The vertex shader decodes it (x 2 - 1) as the
//     view-space tangent T = (cos a, sin a, 0), the quad's rotated right axis. The particle colour's RGB is not drawn.
//   * vertex shader (particle_bump_vs): N = the view's z axis in world space, T to world through VIEWINVERSE,
//     B = cross(N, T); light L = DIR_LIGHT_OBJ_VEC_0 and half vector H = normalize(normalize(eye - v) + L) into that
//     frame (normalised); COLOR0.rgb = SPH_LIGHT_FILL at N x Diffuse + Emissive (the effect's defaults: 1 and 0).
//   * pixel shader: n = normal map x 2 - 1; rgb = 2 x base x (saturate(n.L) x Diffuse x DIR_LIGHT_DIFFUSE_0 + fill);
//     the DX8ATI technique t2 (bump_spec_ps) adds saturate(n.H)^5 x DIR_LIGHT_SPECULAR_0 x Specular x normal.a;
//     alpha = base.a x vertex alpha; alpha test > 8 (ALPHAREF 8, GREATER), z-write on, SRCALPHA / INVSRCALPHA.
//   * 0x182a60: the bump path is off only when the effect runs technique "t0" (fixed function); the port keeps the best
//     technique (t2, specular) as everywhere else (RecordOptions::shader_detail).
// [port] The rotation is used unquantised (the port's quads rotate continuously); the distance fade of the vertex shader
// (DISTANCE_FADE_VALS) is not applied, as for the other particle modes; fog stays the port's particle fog.
// The functions below are the CPU reference of particles.hlsl's mode-4 path (tests).
#pragma once
#include <cstdint>

#include "alamo/assets/math.hpp"
#include "alamo/render/camera.hpp"
#include "alamo/render/lighting.hpp"
#include "alamo/render/particles/particle_data.hpp"

namespace alamo::render::particles {

// Draw modes of ParticleRenderer (particles.hlsl Push::mode).
enum : uint32_t { kDrawOpaque = 0, kDrawAdditive = 1, kDrawAlpha = 2, kDrawModulate = 3, kDrawBump = 4 };

// Draw mode of an emitter (SPEC 3.1 table): 0 opaque, 1/4 additive, 3/6 modulate, 11 bump when `bump` (technique t1/t2;
// false = t0, drawn as plain alpha), the rest alpha. Heat emitters draw as PrimAlpha (SPEC 0x3B).
uint32_t particle_draw_mode(const EmitterDef& e, bool bump = true);
// [port] #1374 whether an emitter writes the TAA / FSR / XeSS reactive mask (ParticleRenderer::draw_reactive): additive
// draws (blend 1 / 4) and blended weather emitters (draw mode alpha: blend 2 / 5 / 7 / 13 and the rest), never heat
// emitters (their own pass), opaque, modulate or the bump draw (they write depth / darken; their history is kept).
bool particle_reactive(const EmitterDef& e);

// The scene light the bump draw reads: DIR_LIGHT_VEC_0 (towards the light, normalised; zero for intensity 0),
// DIR_LIGHT_DIFFUSE_0 = colour x intensity, DIR_LIGHT_SPECULAR_0 = specular x 2 x intensity, SPH_LIGHT_FILL.
struct BumpLight {
    Float3 vector{0, 0, 1};
    Float3 diffuse{1, 1, 1};
    Float3 specular{2, 2, 2};
    SphMatrices sph_fill{};
};
BumpLight bump_light(const Lighting& l);

// Per-particle tangent frame: T = right cos(rotation) + up sin(rotation), N = `back` (the view's z axis), B = cross(N, T).
struct BumpFrame {
    Float3 t, b, n;
};
BumpFrame bump_frame(float rotation, const Float3& right, const Float3& up, const Float3& back);
// normalize(v.T, v.B, v.N) (zero for a zero vector).
Float3 bump_tangent(const BumpFrame& f, const Float3& v);
// The fill of the vertex: saturate(SPH_LIGHT_FILL at normalize(n)).
Float3 bump_fill(const BumpLight& l, const Float3& n);

// The pixel: base and normal-map texels (0..1), vertex alpha, tangent-space light / half vectors, the vertex fill.
// Alpha <= 8 / 255 fails the alpha test (discarded; returned with alpha 0).
assets::Float4 bump_shade(const assets::Float4& base, const assets::Float4& normal_map, float vertex_alpha, const Float3& light_t,
                          const Float3& half_t, const Float3& fill, const BumpLight& l, bool specular);

inline constexpr float kBumpAlphaRef = 8.0f / 255.0f;
inline constexpr float kBumpSpecularPower = 5.0f;  // x * x^4 in bump_spec_ps (not a POWER constant)

}  // namespace alamo::render::particles
