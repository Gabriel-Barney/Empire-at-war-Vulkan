// test_render: main and the tests that stayed (see test_render_common.hpp; the others are in test_render_*.cpp).
#include "test_render_common.hpp"
#include "world_clip.hpp"
#include "renderer_core.hpp"  // RendererCore inspection points (src/, target alamo_render_internal)
#include "renderer_shared.hpp"  // #1147 param_src
#include "alamo/assets/texture.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/render/bombard_flash.hpp"
#include "alamo/render/frame_fade.hpp"
#include "alamo/render/weather_fx.hpp"
#include "alamo/test/memory_files.hpp"

namespace test_render_t {

// ------------------------------------------------------------------------------------------- CPU

// #1147: base-game effects carry the light and skin-palette strings as semantics (m_light0Diffuse : DIR_LIGHT_DIFFUSE_0);
// a translated pass reads the scene light through them, as retail's 0x1af110 matches them on the semantic.
void test_light_semantics() {
    using render::detail::Src;
    auto src = [](const char* name, const char* semantic) {
        fx::Parameter p;
        p.type.name = name;
        p.type.semantic = semantic;
        return render::detail::param_src(p);
    };
    CHECK(src("m_light0Diffuse", "DIR_LIGHT_DIFFUSE_0") == Src::L0Dif);
    CHECK(src("m_light0Vector", "DIR_LIGHT_VEC_0") == Src::L0Vec);
    CHECK(src("m_light0ObjVector", "DIR_LIGHT_OBJ_VEC_0") == Src::L0Obj);
    CHECK(src("m_light0Specular", "DIR_LIGHT_SPECULAR_0") == Src::L0Spec);
    CHECK(src("m_lightAmbient", "GLOBAL_AMBIENT") == Src::Ambient);
    CHECK(src("m_skinMatrixArray", "SKINMATRIXARRAY") == Src::Skin);
    CHECK(src("x", "dir_light_view_vec_0") == Src::L0View);          // case-insensitive
    CHECK(src("DIR_LIGHT_DIFFUSE_0", "") == Src::L0Dif);              // a mod effect naming it after the semantic
    CHECK(src("m_light0Diffuse", "") == Src::Store);                  // no semantic: the material value
}

void test_world_clip() {
    const auto check = [](const assets::Aabb& box, bool patch, bool decoration, const render::Mat4& vp = {}) {
        CHECK(render::detail::patch_outside(vp, box) == patch);
        CHECK(render::detail::decoration_outside(vp, box) == decoration);
    };
    check({{-0.5f, -0.5f, 0.25f}, {0.5f, 0.5f, 0.75f}}, false, false);
    // Every corner is outside, but no single plane excludes the whole box.
    check({{-2, -2, -1}, {2, 2, 2}}, false, false);
    for (auto axis : {&assets::Float3::x, &assets::Float3::y, &assets::Float3::z}) {
        const float low = axis == &assets::Float3::z ? 0.0f : -1.0f;
        assets::Aabb box{{-0.5f, -0.5f, 0.25f}, {0.5f, 0.5f, 0.75f}};
        box.min.*axis = low - 1;
        box.max.*axis = low;
        check(box, false, false);
        box.max.*axis = low - 0.25f;
        check(box, true, true);
        box.min.*axis = 1;
        box.max.*axis = 2;
        check(box, false, false);
        box.min.*axis = 1.25f;
        check(box, true, true);
    }
    check({{3, 0, 0}, {2, 1, 1}}, true, false);
    render::Mat4 vp;
    vp.m[0][3] = 3;
    vp.m[3][3] = 2;
    check({{-1.5f, 0, 1.25f}, {-1, 1, 2}}, false, false, vp);
    check({{0, 0, 1}, {1, 1, 2}}, true, true, vp);
}

// #1956 the part of a water target the visible water samples.
void test_water_lookup_rect() {
    using namespace render::detail;
    render::OrbitCamera cam;
    cam.yaw = -1.5707963f;
    cam.pitch = 0.9f;
    cam.distance = 500.0f;
    cam.fov_x = 0.96f;
    const render::ViewMatrices v = render::make_view(cam, 1280, 720, 10.0f, 7000.0f);
    const assets::Aabb pond{{-40, -30, 0}, {60, 30, 0}};
    const ViewRect tight = lookup_rect(v.view_proj, pond, 0.0f), wide = lookup_rect(v.view_proj, pond, 8.0f);
    CHECK(!tight.empty() && tight.x0 > -1.0f && tight.x1 < 1.0f && tight.y0 > -1.0f && tight.y1 < 1.0f);
    // Every shifted lookup from every point of the water stays inside; w differs over the water, so sample it.
    const render::Mat4 crop = crop_to(v.view_proj, wide);
    for (int i = 0; i <= 10; ++i)
        for (int k = 0; k <= 10; ++k) {
            const render::Float4 c = v.view_proj * render::Float4{-40.0f + 10.0f * static_cast<float>(i), -30.0f + 6.0f * static_cast<float>(k), 0, 1};
            const float x = c.x / c.w, y = c.y / c.w, d = 8.0f / c.w;
            CHECK(x >= tight.x0 - 1e-5f && x <= tight.x1 + 1e-5f && y >= tight.y0 - 1e-5f && y <= tight.y1 + 1e-5f);
            CHECK(x - d >= wide.x0 - 1e-5f && x + d <= wide.x1 + 1e-5f && y - d >= wide.y0 - 1e-5f && y + d <= wide.y1 + 1e-5f);
        }
    CHECK(!patch_outside(crop, pond) && patch_outside(crop, {{300, -30, 0}, {340, 30, 40}}));
    CHECK(!patch_outside(v.view_proj, {{200, -30, 0}, {240, 30, 40}}));  // in the view, but not where the water looks
    // Out of view: behind the camera, beside it, and a box whose corners straddle the view without touching it.
    CHECK(lookup_rect(v.view_proj, {{-40, -3000, 0}, {60, -2900, 0}}, 8.0f).empty());
    CHECK(lookup_rect(v.view_proj, {{3000, -30, 0}, {3100, 30, 0}}, 8.0f).empty());
    // Water under the camera and to the horizon fills the view.
    const ViewRect sea = lookup_rect(v.view_proj, {{-9000, -9000, 0}, {9000, 9000, 0}}, 0.0f);
    CHECK(sea.x0 <= -1.0f && sea.y0 <= -1.0f && sea.x1 >= 1.0f && sea.y1 >= 1.0f);
    ViewRect both;
    both.add(tight);
    both.add({});
    CHECK(both.x0 == tight.x0 && both.y1 == tight.y1);
}

void test_formats() {
    using TF = assets::TextureFormat;
    CHECK(render::to_rhi_format(TF::BC1_RGBA) == rhi::Format::BC1);
    CHECK(render::to_rhi_format(TF::BC2) == rhi::Format::BC2);
    CHECK(render::to_rhi_format(TF::BC3) == rhi::Format::BC3);
    CHECK(render::to_rhi_format(TF::RGBA8) == rhi::Format::RGBA8);
    CHECK(render::to_rhi_format(TF::BGRA8) == rhi::Format::BGRA8);
    CHECK(render::to_rhi_format(TF::R8) == rhi::Format::R8);
    CHECK(render::to_rhi_format(TF::R8G8) == rhi::Format::R8G8);
    CHECK(render::to_rhi_format(TF::Unknown) == rhi::Format::Undefined);
    // The VkFormat names assets documents agree with what rhi creates.
    for (TF f : {TF::BC1_RGBA, TF::BC2, TF::BC3, TF::RGBA8, TF::BGRA8, TF::R8, TF::R8G8, TF::R8G8_SNORM, TF::RGBA8_SNORM,
                 TF::RGBA16F, TF::RGBA32F}) {
        const rhi::Format r = render::to_rhi_format(f);
        CHECK(rhi::to_vk(r) != VK_FORMAT_UNDEFINED);
        CHECK(render::to_rhi_format(f) != rhi::Format::Undefined);
        // Level sizes agree (assets' level math vs rhi's subresource math), incl. tiny BC mips.
        for (uint32_t w : {1u, 2u, 3u, 4u, 5u, 64u, 256u})
            CHECK(assets::texture_level_size(f, w, w) == rhi::subresource_size(r, w, w));
    }
    CHECK(std::string(assets::texture_format_vk_name(TF::BC1_RGBA)) == "VK_FORMAT_BC1_RGBA_UNORM_BLOCK");
    CHECK(rhi::to_vk(rhi::Format::BC1) == VK_FORMAT_BC1_RGBA_UNORM_BLOCK);

    using S = assets::Swizzle;
    rhi::Swizzle out = rhi::Swizzle::A8;
    CHECK(render::to_rhi_swizzle({}, out) && out == rhi::Swizzle::Identity);
    CHECK(render::to_rhi_swizzle({S::R, S::R, S::R, S::One}, out) && out == rhi::Swizzle::RRR1);   // L8
    CHECK(render::to_rhi_swizzle({S::Zero, S::Zero, S::Zero, S::R}, out) && out == rhi::Swizzle::A8);  // A8
    CHECK(render::to_rhi_swizzle({S::R, S::R, S::R, S::G}, out) && out == rhi::Swizzle::RRRG);   // A8L8
    CHECK(render::to_rhi_swizzle({S::R, S::G, S::B, S::One}, out) && out == rhi::Swizzle::X8);
    CHECK(!render::to_rhi_swizzle({S::B, S::G, S::R, S::A}, out) && out == rhi::Swizzle::Identity);
    // rhi's view mapping matches assets' documented mapping for each.
    const VkComponentMapping l8 = rhi::component_mapping(rhi::Swizzle::RRR1);
    CHECK(l8.r == VK_COMPONENT_SWIZZLE_R && l8.g == VK_COMPONENT_SWIZZLE_R && l8.b == VK_COMPONENT_SWIZZLE_R &&
          l8.a == VK_COMPONENT_SWIZZLE_ONE);
    const VkComponentMapping a8 = rhi::component_mapping(rhi::Swizzle::A8);
    CHECK(a8.r == VK_COMPONENT_SWIZZLE_ZERO && a8.a == VK_COMPONENT_SWIZZLE_R);
    const VkComponentMapping la = rhi::component_mapping(rhi::Swizzle::RRRG);
    CHECK(la.r == VK_COMPONENT_SWIZZLE_R && la.a == VK_COMPONENT_SWIZZLE_G);
}

void test_layouts() {
    using ML = materials::VertexLayout;
    struct Case {
        const char* name;
        ML expect;
        bool skinned;
    };
    // The 10 vertex formats of assets model.hpp.
    const Case cases[] = {
        {"alD3dVertN", ML::N, false},
        {"alD3dVertNU2", ML::NU2, false},
        {"alD3dVertNU2C", ML::NU2C, false},
        {"alD3dVertNU2U3U3", ML::NU2U3U3, false},
        {"alD3dVertNU2U3U3C", ML::NU2U3U3C, false},
        {"alD3dVertGrass", ML::NU2, false},
        {"alD3dVertRSkinNU2", ML::RSkinNU2, true},
        {"alD3dVertRSkinNU2U3U3", ML::RSkinNU2U3U3, true},
        {"alD3dVertB4I4NU2", ML::RSkinNU2, true},
        {"alD3dVertB4I4NU2U3U3", ML::RSkinNU2U3U3, true},
    };
    for (const Case& c : cases) {
        const ML l = render::vertex_layout_for(c.name);
        if (l != c.expect) std::printf("  layout %s -> %s\n", c.name, materials::vertex_layout_name(l));
        CHECK(l == c.expect);
        CHECK(materials::vertex_layout_skinned(l) == c.skinned);
        CHECK(render::assets_layout_for(l) == (c.skinned ? assets::VertexLayout::Skinned : assets::VertexLayout::Static));
        CHECK(render::vertex_tables_agree(l));
        // Lower-case spelling is accepted too.
        CHECK(render::vertex_layout_for(alamo::ascii_lower(c.name)) == c.expect);
        render::VertexInputDesc vin;
        CHECK(render::build_vertex_input(l, {}, vin));
        CHECK(vin.binding.stride == 64 && vin.attributes.size() == 6);
    }
    // Traits path (unknown name) and the materials-only RSkinNU2C.
    CHECK(render::vertex_layout_for("alD3dVertRSkinNU2C") == ML::RSkinNU2C);
    assets::VertexFormatTraits t;
    t.known = false;
    t.uv_sets = 1;
    t.tangent_frame = true;
    CHECK(render::vertex_layout_for("alD3dVertSomethingNew", t) == ML::NU2U3U3);
    CHECK(render::vertex_layout_for("garbage", assets::VertexFormatTraits{}) == ML::Unknown);
    // Shader input subset: POSITION, TEXCOORD0, COLOR0 of the static layout.
    const uint32_t locs[] = {0, 2, 5};
    render::VertexInputDesc vin;
    CHECK(render::build_vertex_input(ML::NU2, locs, vin) && vin.attributes.size() == 3);
    CHECK(vin.attributes[2].location == 5 && vin.attributes[2].offset == 56 && vin.attributes[2].format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(render::build_vertex_input(ML::RSkinNU2, locs, vin) && vin.attributes[2].offset == 60);
    CHECK(!render::vertex_tables_agree(ML::PrimVert) && !render::vertex_tables_agree(ML::Unknown));
}

void test_samplers() {
    materials::SamplerKey k;  // linear/linear/linear wrap
    rhi::SamplerKey r = render::to_rhi_sampler(k);
    CHECK(r == rhi::SamplerKey::linear_wrap());
    k.u = k.v = k.w = materials::AddressMode::ClampToEdge;
    CHECK(render::to_rhi_sampler(k) == rhi::SamplerKey::linear_clamp());
    k.mag = k.min = materials::Filter::Nearest;
    k.mip = materials::MipmapMode::Nearest;
    CHECK(render::to_rhi_sampler(k) == rhi::SamplerKey::point_clamp());
    materials::SamplerKey m;
    m.mip_enable = 0;
    m.max_mip_level = 2;
    m.max_anisotropy = 16;
    m.u = materials::AddressMode::MirroredRepeat;
    m.v = materials::AddressMode::ClampToBorder;
    m.border_color = 0xFFFFFFFFu;
    const float bias = -0.5f;
    std::memcpy(&m.mip_lod_bias_bits, &bias, 4);
    r = render::to_rhi_sampler(m, 8);
    CHECK(r.max_anisotropy == 8);
    CHECK(near_eq(r.min_lod, 2.0f) && near_eq(r.max_lod, 2.0f));
    CHECK(r.mip_mode == VK_SAMPLER_MIPMAP_MODE_NEAREST);
    CHECK(r.address_u == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT && r.address_v == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
    CHECK(r.border == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE);
    CHECK(near_eq(r.lod_bias, -0.5f));
    m.border_color = 0x00FFFFFFu;
    CHECK(render::to_rhi_sampler(m).border == VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK);
    m.border_color = 0xFF000000u;
    CHECK(render::to_rhi_sampler(m).border == VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK);
    m.max_anisotropy = 1;
    CHECK(render::to_rhi_sampler(m).max_anisotropy == 0);
    m.u = materials::AddressMode::MirrorClampToEdge;
    CHECK(render::to_rhi_sampler(m).address_u == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE);

    // [port] Renderer-wide anisotropy override: max(key, override) for linear minification, capped.
    materials::SamplerKey lin;  // plain trilinear, max_anisotropy 1
    CHECK(render::to_rhi_sampler(lin, 16, 0) == render::to_rhi_sampler(lin));  // off = today's key
    CHECK(render::to_rhi_sampler(lin, 16, 1).max_anisotropy == 0);
    CHECK(render::to_rhi_sampler(lin, 16, 4).max_anisotropy == 4);
    CHECK(render::to_rhi_sampler(lin, 16, 16).max_anisotropy == 16);
    CHECK(render::to_rhi_sampler(lin, 8, 16).max_anisotropy == 8);  // device cap wins
    CHECK(render::to_rhi_sampler(lin, 1, 16).max_anisotropy == 0);  // no samplerAnisotropy
    {
        rhi::SamplerKey a = render::to_rhi_sampler(lin, 16, 8), b = render::to_rhi_sampler(lin);
        b.max_anisotropy = 8;
        CHECK(a == b);  // only the anisotropy changes
    }
    lin.max_anisotropy = 8;  // the material asks for more than the setting: kept
    CHECK(render::to_rhi_sampler(lin, 16, 2).max_anisotropy == 8);
    CHECK(render::to_rhi_sampler(lin, 16, 16).max_anisotropy == 16);
    materials::SamplerKey pt;  // point minification (Tree): untouched, even with linear magnification
    pt.min = materials::Filter::Nearest;
    CHECK(render::to_rhi_sampler(pt, 16, 16).max_anisotropy == 0);
    CHECK(render::to_rhi_sampler(pt, 16, 16) == render::to_rhi_sampler(pt));
    pt.mag = materials::Filter::Nearest;
    CHECK(render::to_rhi_sampler(pt, 16, 16) == render::to_rhi_sampler(pt));
    pt.max_anisotropy = 4;  // an explicit anisotropic key stays as the material set it
    CHECK(render::to_rhi_sampler(pt, 16, 16).max_anisotropy == 4);
    CHECK(render::anisotropy_level(0, 16) == 0 && render::anisotropy_level(1, 16) == 0);
    CHECK(render::anisotropy_level(2, 16) == 2 && render::anisotropy_level(16, 16) == 16);
    CHECK(render::anisotropy_level(64, 16) == 16 && render::anisotropy_level(16, 8) == 8);
    {   // [port] Texture detail: bits 8..15 of the override skip top mip levels (minLod) of linearly minified, mip-mapped keys.
        materials::SamplerKey tri;
        CHECK(render::to_rhi_sampler(tri, 16, 0 | (0u << 8)) == render::to_rhi_sampler(tri));
        CHECK(render::to_rhi_sampler(tri, 16, 2u << 8).min_lod == 2.0f && render::to_rhi_sampler(tri, 16, 2u << 8).max_anisotropy == 0);
        CHECK(render::to_rhi_sampler(tri, 16, 4u | (3u << 8)).min_lod == 3.0f && render::to_rhi_sampler(tri, 16, 4u | (3u << 8)).max_anisotropy == 4);
        materials::SamplerKey base = tri;
        base.max_mip_level = 5;  // the material already starts lower: kept
        CHECK(render::to_rhi_sampler(base, 16, 2u << 8).min_lod == 5.0f);
        materials::SamplerKey nomip = tri;
        nomip.mip_enable = 0;  // level 0 only: nothing to skip
        CHECK(render::to_rhi_sampler(nomip, 16, 3u << 8) == render::to_rhi_sampler(nomip));
        materials::SamplerKey nearest = tri;
        nearest.min = materials::Filter::Nearest;  // point minification: lookups and UI keep level 0
        CHECK(render::to_rhi_sampler(nearest, 16, 3u << 8) == render::to_rhi_sampler(nearest));
    }
    CHECK(render::anisotropy_level(16, 1) == 0 && render::anisotropy_level(4, 0) == 0);
}

void test_camera() {
    // Perspective: depth 0 at near, 1 at far (D3DXMatrixPerspectiveFovRH, camera looks down -Z).
    const render::Mat4 p = render::perspective_rh(1.0f, 1.5f, 2.0f, 500.0f);
    CHECK(near_eq(project(p, {0, 0, -2}).z, 0.0f));
    CHECK(near_eq(project(p, {0, 0, -500}).z, 1.0f, 1e-3f));
    CHECK(project(p, {0, 0, -50}).z > 0.0f && project(p, {0, 0, -50}).z < 1.0f);
    CHECK(project(p, {0, 0, -10}).w > 0.0f);  // in front -> positive w
    // Vertical FOV 1 rad: a point at angle 0.5 above the axis lands on y = +1 (clip Y up).
    CHECK(near_eq(project(p, {0, std::tan(0.5f) * 10.0f, -10}).y, 1.0f));
    // Horizontal FOV -> vertical: x edge at aspect.
    const float fx = 1.2f, aspect = 16.0f / 9.0f;
    const float fy = render::fov_y_from_horizontal(fx, aspect);
    CHECK(near_eq(std::tan(fy * 0.5f) * aspect, std::tan(fx * 0.5f)));
    const render::Mat4 p2 = render::perspective_rh(fy, aspect, 1.0f, 100.0f);
    CHECK(near_eq(project(p2, {std::tan(fx * 0.5f) * 10.0f, 0, -10}).x, 1.0f));

    // look_at: Z up, right-handed. Camera on -Y looking at the origin: +X is right, +Z is up.
    const render::Mat4 v = render::look_at_rh({0, -10, 0}, {0, 0, 0});
    const render::Float4 o = v * render::Float4{0, 0, 0, 1};
    CHECK(near_eq(o.x, 0) && near_eq(o.y, 0) && near_eq(o.z, -10.0f));  // 10 units in front (-Z)
    const render::Float4 rx = v * render::Float4{1, 0, 0, 1};
    CHECK(near_eq(rx.x, 1.0f));
    const render::Float4 uz = v * render::Float4{0, 0, 1, 1};
    CHECK(near_eq(uz.y, 1.0f));
    const render::Mat4 vi = v.inverse_affine();
    const render::Float4 e = vi * render::Float4{0, 0, 0, 1};
    CHECK(near_eq(e.x, 0) && near_eq(e.y, -10.0f) && near_eq(e.z, 0));

    // Orbit camera framing a sphere keeps it inside the frustum, and make_view composes VP = P * V.
    render::OrbitCamera cam;
    cam.frame({10, 20, 30}, 50.0f, aspect);
    const render::ViewMatrices vm = render::make_view(cam, 1600, 900);
    const render::Float4 c = project(vm.view_proj, {10, 20, 30});
    CHECK(near_eq(c.x, 0.0f) && near_eq(c.y, 0.0f) && c.z > 0.0f && c.z < 1.0f);
    float zn = 0, zf = 0;
    cam.clip_planes(zn, zf);
    CHECK(zn > 0 && zn < cam.distance - 50.0f && zf > cam.distance + 50.0f);
    // The sphere's top (Z up) projects inside +y; its horizontal extremes inside |x| <= 1.
    const Float3 eye = cam.eye();
    CHECK(eye.z > 30.0f);  // positive pitch: above the target
    const render::Float4 top = project(vm.view_proj, {10, 20, 80});
    CHECK(top.y > 0.0f && top.y <= 1.0f);
    materials::FrameCB cb;
    render::fill_frame_cb(vm, 1.5f, cb);
    CHECK(near_eq(cb.view_proj_eye[3].z, vm.view_proj.m[3][2]) && near_eq(cb.time_pad.x, 1.5f));
    CHECK(near_eq(cb.resolution_constants.x, 1600.0f) && near_eq(cb.resolution_constants.w, 0.5f / 900.0f));

    {   // #2117: a caster's front cap stays behind the surface it is made from and a unit's silhouette in front of it, also with
        // a near clip of 1 and thousands of units from the origin (a Thrawn's Revenge land map), whichever way the shaders
        // make their clip positions.
        uint32_t cap_in_front = 0, cap_in_front_vp = 0, silhouette_behind = 0;
        for (int i = 0; i < 400; ++i) {
            const auto step = static_cast<float>(i);
            render::OrbitCamera orbit;
            orbit.target = {4300.0f + 0.37f * step, 7300.0f + 0.61f * step, 20.0f};
            orbit.yaw = 0.8f + 0.004f * step;
            orbit.pitch = 0.6f;
            orbit.distance = 300.0f + 10.0f * step;
            const render::ViewMatrices lv = render::make_view(orbit, 1920, 1080, 1.0f, 15007.5f);
            const render::ViewMatrices sil = render::silhouette_view(lv);
            materials::FrameCB scene, shadow;
            render::fill_frame_cb(lv, 0.0f, scene);
            render::fill_frame_cb(render::shadow_volume_view(lv), 0.0f, shadow);
            render::Mat3x4 world;
            world.m[0][0] = world.m[1][1] = 0.8f;
            world.m[0][1] = -0.6f;
            world.m[1][0] = 0.6f;
            world.m[0][3] = orbit.target.x - 60.3f;
            world.m[1][3] = orbit.target.y + 41.7f;
            const render::Float4 vertex{23.17f, -31.91f, 57.43f, 1.0f};
            const render::Float4 at = render::Mat4::from(world) * vertex;
            auto depth = [&at](const materials::FrameCB& f) {  // WorldToClip() in common.hlsli
                const float rx = at.x - f.eye_pos.x, ry = at.y - f.eye_pos.y, rz = at.z - f.eye_pos.z;
                auto row = [&](const materials::float4& r) { return r.x * rx + r.y * ry + r.z * rz + r.w; };
                return row(f.view_proj_eye[2]) / row(f.view_proj_eye[3]);
            };
            const render::Mat3x4 near_world = render::eye_relative(world, lv.eye);
            const render::Float4 wvp = render::eye_view_proj(lv) * render::Mat4::from(near_world) * vertex;
            const render::Float4 sil_wvp = render::eye_view_proj(sil) * render::Mat4::from(near_world) * vertex;
            const render::Float4 sil_vp = sil.view_proj * at;
            const float surface = depth(scene), cap = depth(shadow);
            const render::Float4 vp = lv.view_proj * at;  // a translated effect that binds VIEWPROJECTION
            if (cap <= surface || cap <= wvp.z / wvp.w) ++cap_in_front;
            if (cap <= vp.z / vp.w) ++cap_in_front_vp;
            if (sil_wvp.z / sil_wvp.w >= surface || sil_vp.z / sil_vp.w >= surface) ++silhouette_behind;
        }
        std::printf("camera: front cap in front of its surface in %u of 400 views, %u through VIEWPROJECTION\n", cap_in_front, cap_in_front_vp);
        // Such an effect still rounds in world space, so a rare view may fail. The old arithmetic did in 16 of these.
        CHECK(cap_in_front == 0 && silhouette_behind == 0 && cap_in_front_vp < 4);
    }

    {   // Background camera (legacy docs/re/SPACE_AND_OPEN.md D.7 2) = the main camera except near 10 / far 100000: same view,
        // eye, view_inv and FOV terms (bit for bit), only the depth terms differ.
        render::OrbitCamera sc;
        sc.target = {241.0f, -57.0f, 0.0f};
        sc.yaw = -1.5707963f;
        sc.pitch = 50.0f * 0.017453293f;
        sc.distance = 1000.0f;
        sc.fov_x = render::tactical_fov_x(55.0f, 16.0f / 9.0f);
        const render::ViewMatrices mv = render::make_view(sc, 1280, 720, 10.0f, 7000.0f);
        const render::ViewMatrices bv = render::background_view(mv);
        CHECK(std::memcmp(&bv.view, &mv.view, sizeof mv.view) == 0 && std::memcmp(&bv.view_inv, &mv.view_inv, sizeof mv.view_inv) == 0);
        CHECK(bv.eye.x == mv.eye.x && bv.eye.y == mv.eye.y && bv.eye.z == mv.eye.z && bv.width == mv.width && bv.height == mv.height);
        CHECK(bv.proj.m[0][0] == mv.proj.m[0][0] && bv.proj.m[1][1] == mv.proj.m[1][1] && bv.proj.m[0][2] == mv.proj.m[0][2] &&
              bv.proj.m[1][2] == mv.proj.m[1][2]);
        const render::ViewMatrices ref = render::make_view(sc, 1280, 720, render::kBackgroundNear, render::kBackgroundFar);
        CHECK(near_eq(bv.proj.m[2][2], ref.proj.m[2][2]) && near_eq(bv.proj.m[2][3], ref.proj.m[2][3]));
        // A point 50000 ahead: outside the main frustum (far 7000), inside the background one; same x / y in both.
        const Float3 fwd{mv.view.m[2][0] * -1.0f, mv.view.m[2][1] * -1.0f, mv.view.m[2][2] * -1.0f};
        const Float3 far_pt{mv.eye.x + fwd.x * 50000.0f, mv.eye.y + fwd.y * 50000.0f, mv.eye.z + fwd.z * 50000.0f};
        const render::Float4 pm = project(mv.view_proj, far_pt), pb = project(bv.view_proj, far_pt);
        CHECK(pm.z > 1.0f && pb.z > 0.0f && pb.z < 1.0f && near_eq(pm.x, pb.x) && near_eq(pm.y, pb.y));
        // Default Space_Mode pose (D.7 2): eye = look-at + 1000 x (0, -0.643, 0.766).
        CHECK(std::fabs(mv.eye.x - 241.0f) < 0.1f && std::fabs(mv.eye.y - (-57.0f - 642.8f)) < 0.5f && std::fabs(mv.eye.z - 766.0f) < 0.5f);
    }
}

// [port] SSAO depth reconstruction (ssao.hpp, the CPU mirror of ssao.hlsl's ViewPos): view point -> uv + depth ->
// view point round trip for a perspective projection (normal and reversed depth, sub-pixel offset) and an orthographic one.
// [port: Gabriel] Render scale is a share of the pixels: each side x sqrt(scale).
void test_render_scale_extent() {
    const VkExtent2D uhd{3840, 2160};
    const VkExtent2D s75 = render::render_scale_extent(uhd, 0.75f);
    CHECK(s75.width == 3326 && s75.height == 1871);
    const VkExtent2D s50 = render::render_scale_extent(uhd, 0.5f);
    CHECK(s50.width == 2715 && s50.height == 1527);
    const VkExtent2D same = render::render_scale_extent(uhd, 1.0f);
    CHECK(same.width == 3840 && same.height == 2160);
    const VkExtent2D above = render::render_scale_extent(uhd, 2.0f);  // never above native
    CHECK(above.width == 3840 && above.height == 2160);
    const VkExtent2D low = render::render_scale_extent(uhd, 0.01f);  // clamped to kRenderScaleMin: half each side
    CHECK(low.width == 1920 && low.height == 1080);
    const VkExtent2D fhd = render::render_scale_extent({1920, 1080}, 0.75f);
    CHECK(fhd.width == 1663 && fhd.height == 935);
    const VkExtent2D tiny = render::render_scale_extent({1, 1}, 0.25f);
    CHECK(tiny.width == 1 && tiny.height == 1);
}

void test_ssao_math() {
    render::Mat4 persp = render::perspective_rh(0.8f, 16.0f / 9.0f, 10.0f, 7000.0f);
    render::Mat4 jitter = persp;
    jitter.m[0][2] = 0.0007f;  // TAA-style sub-pixel offsets
    jitter.m[1][2] = -0.0011f;
    render::Mat4 reversed = persp;  // depth 1 at near, 0 at far
    reversed.m[2][2] = -persp.m[2][2] - 1.0f;
    reversed.m[2][3] = -persp.m[2][3];
    render::Mat4 ortho;
    ortho.m[0][0] = 0.01f;
    ortho.m[1][1] = 0.02f;
    ortho.m[2][2] = -1.0f / 990.0f;
    ortho.m[2][3] = -10.0f / 990.0f;
    const Float3 pts[4] = {{0, 0, -10.5f}, {12, -7, -100}, {-300, 210, -1500}, {2000, 900, -6500}};
    for (const render::Mat4* m : {&persp, &jitter, &reversed, &ortho}) {
        const render::SsaoProjection k = render::ssao_projection(*m);
        for (const Float3& p : pts) {
            if (m == &ortho && p.z < -1000.0f) continue;
            float u = 0, v = 0, d = 0;
            render::ssao_project(k, p, u, v, d);
            const Float3 q = render::ssao_view_position(k, u, v, d);
            const float tol = 1e-3f * std::max(1.0f, -p.z);
            CHECK(std::fabs(q.x - p.x) <= tol && std::fabs(q.y - p.y) <= tol && std::fabs(q.z - p.z) <= tol);
            CHECK(d >= 0.0f && d <= 1.0f);
            // Same depth and NDC as the projection matrix itself (y down in uv).
            const render::Float4 c = *m * render::Float4{p.x, p.y, p.z, 1.0f};
            CHECK(near_eq(d, c.z / c.w, 1e-5f) && near_eq(u, 0.5f + 0.5f * c.x / c.w, 1e-5f) && near_eq(v, 0.5f - 0.5f * c.y / c.w, 1e-5f));
        }
    }
    // Normal depth: near plane at 0, far at 1; reversed: near at 1.
    const render::SsaoProjection kp = render::ssao_projection(persp), kr = render::ssao_projection(reversed);
    CHECK(near_eq(render::ssao_view_position(kp, 0.5f, 0.5f, 0.0f).z, -10.0f, 1e-3f));
    CHECK(near_eq(render::ssao_view_position(kp, 0.5f, 0.5f, 1.0f).z, -7000.0f, 1.0f));
    CHECK(near_eq(render::ssao_view_position(kr, 0.5f, 0.5f, 1.0f).z, -10.0f, 1e-3f));
    // Screen corner uv (0, 0) = top-left = (-x, +y) in view space.
    const Float3 tl = render::ssao_view_position(kp, 0.0f, 0.0f, 0.5f);
    CHECK(tl.x < 0.0f && tl.y > 0.0f);
}

// #1997 the GTAO slice integral (ssao.hpp gtao_slice) on known shapes, seen from several sides: the visibility of a point on
// the ground (normal +z) next to long walls has a closed form, so horizon angles of the exact shapes must give it.
void test_gtao_visibility() {
    constexpr float kPi = 3.14159265f;
    const auto dot = [](const Float3& a, const Float3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    const auto along = [](const Float3& a, float x, const Float3& b, float y) {
        return Float3{a.x * x + b.x * y, a.y * x + b.y * y, a.z * x + b.z * y};
    };
    // Walls along y at x = +distance and x = -distance, `h1` and `h2` high (0: none). A ray leaves the point unblocked?
    struct Walls {
        float distance = 1, h1 = 0, h2 = 0;
        bool blocks(const Float3& r) const {
            if (r.z < 0.0f) return true;
            const float h = r.x > 0.0f ? h1 : h2;
            return h > 0.0f && r.z * distance < h * std::fabs(r.x);
        }
    };
    const auto visibility = [&](const Walls& shape, const Float3& v, int slices, float turn) {
        const Float3 up{0, 0, 1};
        const Float3 side = std::fabs(v.x) < 0.9f ? Float3{1, 0, 0} : Float3{0, 1, 0};
        const Float3 flat = along(side, 1.0f, v, -dot(side, v));
        const Float3 a = along(flat, 1.0f / std::sqrt(dot(flat, flat)), flat, 0.0f);
        const Float3 b{v.y * a.z - v.z * a.y, v.z * a.x - v.x * a.z, v.x * a.y - v.y * a.x};
        float seen = 0, open = 0;
        for (int i = 0; i < slices; ++i) {
            const float phi = (static_cast<float>(i) + turn) * kPi / static_cast<float>(slices);
            const Float3 t = along(a, std::cos(phi), b, std::sin(phi));
            const auto horizon = [&](float sign) {  // the first blocked angle from the view direction, as its cosine
                for (int k = 0; k <= 2000; ++k) {
                    const float angle = kPi * static_cast<float>(k) / 2000.0f;
                    if (shape.blocks(along(v, std::cos(angle), t, sign * std::sin(angle)))) return std::cos(angle);
                }
                return -1.0f;
            };
            const render::GtaoSlice s = render::gtao_slice(dot(up, v), dot(up, t), horizon(1.0f), horizon(-1.0f));
            seen += s.seen;
            open += s.open;
        }
        CHECK(near_eq(open / static_cast<float>(slices), 1.0f, slices > 8 ? 2e-3f : 0.25f));
        return seen / open;
    };
    // The share of the sky a long wall takes from the ground at `distance` from it: (1 - cos(its elevation angle)) / 2.
    const auto wall = [](float height, float distance) { return 0.5f * (1.0f - distance / std::sqrt(distance * distance + height * height)); };
    const Float3 views[3] = {{0, 0, 1}, {-0.48f, 0.36f, 0.8f}, {0.0f, -0.8f, 0.6f}};
    for (const Float3& v : views) {
        for (const int slices : {2, 64})  // an open plane is exactly open however few slices look at it
            for (const float turn : {0.0f, 0.37f, 0.8f}) CHECK(near_eq(visibility({}, v, slices, turn), 1.0f, 2e-3f));
        CHECK(near_eq(visibility({1.0f, 1e6f, 0.0f}, v, 64, 0.5f), 0.5f, 5e-3f));  // the foot of an endless wall
        CHECK(near_eq(visibility({1.0f, 0.5f, 0.0f}, v, 64, 0.5f), 1.0f - wall(0.5f, 1.0f), 5e-3f));  // beside a low slab
        CHECK(near_eq(visibility({1.0f, 0.5f, 0.75f}, v, 64, 0.5f), 1.0f - wall(0.5f, 1.0f) - wall(0.75f, 1.0f), 5e-3f));  // between two
    }
}

// #314 the bombardment flash (0x52aa50): the envelope rises to 1 at 0.85 of the life and falls to 0 at its end, the
// direction leans from the camera's look-at toward the shot; a light leaves at age >= life.
void test_bombard_flash() {
    render::BombardFlashes f;
    f.add({0, 0, 0}, {1, 0.2f, 0.2f}, 0.4f, 0);  // no life: no light
    CHECK(f.live() == 0);
    f.add({750, 0, 0}, {1, 0.2f, 0.2f}, 0.4f, 20);  // 20 frames: peak at age 17
    f.step(0, 0);  // age 0: envelope 0
    CHECK(f.lights().size() == 1 && f.lights()[0].color.x == 0.0f);
    // d = 750 / 1500 = 0.5 -> (0.5, 0, sqrt(0.75))
    CHECK(near_eq(f.lights()[0].direction.x, 0.5f, 1e-5f) && near_eq(f.lights()[0].direction.z, std::sqrt(0.75f), 1e-5f));
    for (int a = 1; a < 17; ++a) f.step(0, 0);
    f.step(0, 0);  // age 17: 17 / 17 = 1
    CHECK(near_eq(f.lights()[0].color.x, 0.4f, 1e-5f) && near_eq(f.lights()[0].color.y, 0.08f, 1e-5f));
    f.step(0, 0);  // age 18: 1 - (18 - 17) / 3
    CHECK(near_eq(f.lights()[0].color.x, 0.4f * (2.0f / 3.0f), 1e-4f));
    f.step(0, 0);  // age 19 -> 20: dropped before the sum
    CHECK(f.lights().empty() && f.live() == 0);
    // far from the camera (|d| >= 1): horizontal
    f.add({0, -3000, 0}, {1, 1, 1}, 1.0f, 10);
    f.step(0, 0);
    CHECK(near_eq(f.lights()[0].direction.y, -1.0f, 1e-5f) && f.lights()[0].direction.z == 0.0f);
    // the lights reach both SH sets like the lightning flash; the frame ambient is unchanged
    render::Lighting l = render::Lighting::land_default();
    const render::SceneLightConstants base = render::scene_light_constants(l);
    l.bombard = {render::DirLight{{0, 0, 1}, {0.5f, 0.1f, 0.1f}, {0, 0, 0}, 1.0f}};
    const render::SceneLightConstants lit = render::scene_light_constants(l);
    bool fill_changed = false, all_changed = false;
    for (size_t i = 0; i < lit.sph_fill.size(); ++i) {
        const auto ne = [](const materials::float4& a, const materials::float4& b) { return a.x != b.x || a.y != b.y || a.z != b.z || a.w != b.w; };
        fill_changed = fill_changed || ne(lit.sph_fill[i], base.sph_fill[i]);
        all_changed = all_changed || ne(lit.sph_all[i], base.sph_all[i]);
    }
    CHECK(fill_changed && all_changed);
    materials::FrameCB cb{}, cb0{};
    render::fill_frame_lights(l, cb);
    l.bombard.clear();
    render::fill_frame_lights(l, cb0);
    CHECK(cb.light_ambient.x == cb0.light_ambient.x);
}

// #66 FrameEffectAlpha (0x25fb10 / 0x25fb30 / 0x181c50): a request captures the frame it is made in; the next frames
// draw the capture with alpha 1 - t / 0.25. t grows by 0.025 per retail frame, 60 of them a second: 10 frames or 1/6 s.
void test_frame_fade() {
    render::FrameFade f;
    constexpr float kFrame = 1.0f / 60, kSlow = 1.0f / 15;  // t += 0.025 and 0.1
    render::FrameFade::Step s = f.frame(kSlow);
    CHECK(s.alpha == 0.0f && !s.capture && !f.active());  // nothing requested
    f.request();
    s = f.frame(kSlow);
    CHECK(s.capture && s.alpha == 0.0f && f.active() && !f.pending());
    s = f.frame(kSlow);
    CHECK(!s.capture && std::fabs(s.alpha - 0.6f) < 1e-4f);
    s = f.frame(kSlow);
    CHECK(!s.capture && std::fabs(s.alpha - 0.2f) < 1e-4f);
    s = f.frame(kSlow);
    CHECK(!s.capture && s.alpha == 0.0f && !f.active());
    // a request while a fade runs: that frame's step first, then the capture restarts the fade
    f.request();
    (void)f.frame(kSlow);
    f.request();
    s = f.frame(kSlow);
    CHECK(s.capture && std::fabs(s.alpha - 0.6f) < 1e-4f);
    s = f.frame(kSlow);
    CHECK(std::fabs(s.alpha - 0.6f) < 1e-4f);
    // a failed copy (0x181c20 false) does not start the fade
    f.reset();
    f.request();
    s = f.frame(kSlow);
    f.capture_failed();
    s = f.frame(kSlow);
    CHECK(s.alpha == 0.0f && !f.active());
    // The same length at every frame rate.
    for (const int hz : {60, 240}) {
        f.reset();
        f.request();
        (void)f.frame(kFrame);
        int frames = 0;
        for (float last = 1.0f; f.active(); ++frames) {
            s = f.frame(1.0f / static_cast<float>(hz));
            CHECK(s.alpha < last);
            last = s.alpha;
        }
        CHECK(std::abs(frames - hz / 6) <= 1);
    }
}

// Planet spin (legacy docs/re/SPACE_AND_OPEN.md D.7 4): the planets' _IDLE_00 clip turns bone Hoth +360 deg about local Z over
// 240 frames at fps 1.0; clip time = ticks / 30 x Idle_Anim_00_Rate_Mod. This checks the time base with
// assets::sample's generic loop (period = frame count). R3: MapScene itself now wraps at count - 1 like the original
// (legacy docs/re/ANIM_PARTICLES.md A.9: one revolution per 239 s); that rule is tested in engine/anim (alamo_anim_tests).
void test_idle_spin() {
    CHECK(render::MapScene::idle_anim_seconds(1800, 1.0f) == 60.0f);   // 60 s of 30 Hz ticks
    CHECK(render::MapScene::idle_anim_seconds(1800, 0.25f) == 15.0f);  // Coruscant_Backdrop rate 0.25
    CHECK(render::MapScene::idle_anim_seconds(0, 1.0f) == 0.0f);
    assets::Skeleton sk;
    sk.names = {"Root", "Hoth"};
    sk.parents = {-1, 0};
    sk.visible = {1, 1};
    sk.billboard_mode = {0, 0};
    sk.bind_local = {Mat3x4{}, Mat3x4{}};
    sk.finalize();
    assets::AnimationClip clip;
    clip.fps = 1.0f;
    clip.frame_count = 240;
    assets::BoneTrack tr;
    tr.bone_name = "Hoth";
    tr.translation = {Float3{}};
    tr.scale = {Float3{1, 1, 1}};
    for (uint32_t f = 0; f < clip.frame_count; ++f) {
        const double a = 0.5 * 2.0 * 3.14159265358979323846 * static_cast<double>(f) / 240.0;
        tr.rotation.push_back({0.0f, 0.0f, static_cast<float>(std::sin(a)), static_cast<float>(std::cos(a))});
    }
    clip.tracks.push_back(tr);
    auto angle_at = [&](uint64_t tick, float rate) {
        assets::Pose pose;
        assets::sample(sk, clip, render::MapScene::idle_anim_seconds(tick, rate), true, pose);
        std::vector<Mat3x4> world(sk.size());
        assets::compute_world(sk, pose.local, world);
        return z_angle_deg(world[1]);
    };
    const float a60 = angle_at(60 * 30, 1.0f), a0 = angle_at(0, 1.0f), a120 = angle_at(120 * 30, 1.0f);
    std::printf("idle spin: t=0 %.3f deg, t=60 s %.3f deg, t=120 s %.3f deg, rate 0.25 t=240 s %.3f deg\n", static_cast<double>(a0),
                static_cast<double>(a60), static_cast<double>(a120), static_cast<double>(angle_at(240 * 30, 0.25f)));
    CHECK(near_eq(a0, 0.0f, 1e-3f) && near_eq(a60, 90.0f, 1e-3f) && near_eq(std::fabs(a120), 180.0f, 1e-3f));
    CHECK(near_eq(angle_at(240 * 30, 0.25f), 90.0f, 1e-3f));         // 960 s per revolution at 0.25
    CHECK(near_eq(angle_at(240 * 30, 1.0f), 0.0f, 1e-3f));           // looped: one full turn per 240 s
    CHECK(near_eq(angle_at(60 * 30 + 1, 1.0f), 90.0f + 360.0f / 240.0f / 30.0f, 1e-3f));  // one tick = 1/30 frame
}

void test_lod() {
    CHECK(render::choose_lod(-1, 1.0f) == -1);
    CHECK(render::choose_lod(2, 1.0f) == 2);
    CHECK(render::choose_lod(2, 0.0f) == 0);
    CHECK(render::choose_lod(2, 0.5f) == 1);
    CHECK(render::choose_lod(2, 0.34f) == 1);
    CHECK(render::choose_lod(2, 0.33f) == 0);
    CHECK(render::choose_lod(0, 1.0f) == 0);
    CHECK(render::mesh_alt_index("HULL_ALT1") == 1);
    CHECK(render::mesh_alt_index("hull_alt0_lod2") == 0);
    CHECK(render::mesh_alt_index("HULL_LOD1") == -1);
    CHECK(render::mesh_alt_index("land_art_ALT11") == 11 && render::mesh_alt_index("land_art_ALT48") == 48);  // TR organiser board
    assets::ModelAsset m;
    m.meshes = {mesh("BODY", -1), mesh("BODY_LOD0", 0), mesh("BODY_LOD1", 1), mesh("BODY_LOD2", 2), mesh("FLASH", -1, true),
                mesh("DMG_ALT1", -1), mesh("DMG_ALT0", -1)};
    CHECK(render::max_lod(m.meshes) == 2);
    const render::MeshSelection s = render::select_meshes(m);
    CHECK(s.lod == 2);
    const uint8_t expect[] = {1, 0, 0, 1, 0, 0, 1};
    for (size_t i = 0; i < m.meshes.size(); ++i) CHECK(s.mesh_visible[i] == expect[i]);
    const render::MeshSelection s0 = render::select_meshes(m, 0.0f, 1);
    CHECK(s0.lod == 0 && s0.mesh_visible[1] && !s0.mesh_visible[3] && s0.mesh_visible[5] && !s0.mesh_visible[6]);
    // Submesh filter: render geometry only, hidden flag, visible mesh.
    for (uint32_t i = 0; i < 4; ++i) {
        assets::Submesh sm;
        sm.mesh = i == 3 ? 1 : 0;
        sm.vertex_count = 3;
        sm.index_count = 3;
        if (i == 1) sm.flags = assets::kSubmeshShadowVolume;
        if (i == 2) sm.flags = assets::kSubmeshHidden;
        m.submeshes.push_back(sm);
    }
    const std::vector<uint32_t> d = render::drawable_submeshes(m, s);
    CHECK(d.size() == 1 && d[0] == 0);
    {   // + an ALO-hidden shadow volume: uploaded (masked) only with shadow volumes and include_hidden both on.
        assets::ModelAsset mv = m;
        assets::Submesh hv;
        hv.mesh = 0;
        hv.vertex_count = 3;
        hv.index_count = 3;
        hv.flags = assets::kSubmeshShadowVolume | assets::kSubmeshHidden;
        mv.submeshes.push_back(hv);
        using U = std::vector<uint32_t>;
        CHECK(render::drawable_submeshes(mv, s) == (U{0}));
        CHECK(render::drawable_submeshes(mv, s, true) == (U{0, 1}));
        CHECK(render::drawable_submeshes(mv, s, false, true) == (U{0, 2}));
        CHECK(render::drawable_submeshes(mv, s, true, true) == (U{0, 1, 2, 4}));
    }
    materials::PsoKey k;
    CHECK(render::blend_mode_for_key(k) == render::BlendMode::Opaque);
    k.blend_enable = 1;
    k.src_color = materials::BlendFactor::SrcAlpha;
    k.dst_color = materials::BlendFactor::OneMinusSrcAlpha;
    CHECK(render::blend_mode_for_key(k) == render::BlendMode::Alpha);
    k.dst_color = materials::BlendFactor::One;
    CHECK(render::blend_mode_for_key(k) == render::BlendMode::Additive);
    // LOD detail (legacy docs/re/SPACE_AND_OPEN.md B.4): d = min(LOD_Bias x coverage, (MeshDetail + 1) / 2), bias 4 default.
    CHECK(render::kDefaultLodBias == 4.0f && render::Instance{}.lod_bias == 4.0f);
    CHECK(near_eq(render::lod_detail(4.0f, 0.1f, 1.0f), 0.4f) && near_eq(render::lod_detail(4.0f, 0.5f, 1.0f), 1.0f));
    CHECK(near_eq(render::lod_detail(4.0f, 0.5f, 0.0f), 0.5f) && near_eq(render::lod_detail(0.5f, 0.2f, 1.0f), 0.1f));
    CHECK(render::choose_lod(2, render::lod_detail(4.0f, 0.1f, 1.0f)) == 1 && render::choose_lod(2, render::lod_detail(1.0f, 0.1f, 1.0f)) == 0);
    {   // #1956 size in a target: a box 2 units wide seen by a view 20 units wide covers a tenth of it.
        render::Mat4 vp;
        vp.m[0][0] = vp.m[1][1] = 0.1f;
        const float coverage = render::screen_coverage(vp.m, {{-1, -0.5f, 0}, {1, 0.5f, 0}});
        CHECK(near_eq(render::coverage_pixels(coverage, 512), 51.2f, 1e-2f) && render::coverage_pixels(0.0f, 512) == 0.0f);
        const auto high = render::WorldRenderer::water_view_rule(2), low = render::WorldRenderer::water_view_rule(1);
        CHECK(high.lod_scale == 1.0f && high.min_pixels == 0.0f);  // the highest level keeps the look
        CHECK(low.lod_scale < high.lod_scale && low.min_pixels > high.min_pixels);
    }
    // Hidden meshes (B.9): Damage_Decal names (exact, case-insensitive) + STEALTH/buildup/charged substrings;
    // without XML the *_BLAST* fallback.
    CHECK(render::fallback_damage_decal_rule("HP_F-R_Blast") && render::fallback_damage_decal_rule("hp_trac_blast") && !render::fallback_damage_decal_rule("Girders01"));
    CHECK(render::is_state_mesh("Hull_STEALTH") && render::is_state_mesh("Gun_BuildUp_01") && render::is_state_mesh("charged_fx") &&
          !render::is_state_mesh("HULL"));
    assets::ModelAsset dm;
    dm.meshes = {mesh("HULL", -1), mesh("HP_M-C_Blast", -1), mesh("Cloak_Stealth", -1), mesh("HP_X_BLAST", -1)};
    CHECK(render::select_meshes(dm, 1.0f, 0, false).mesh_visible[1] == 0);
    CHECK(render::select_meshes(dm, 1.0f, 0, false).damage_hidden == 3);
    CHECK(render::select_meshes(dm, 1.0f, 0, true).mesh_visible[1] == 1);
    const render::DamageDecalRule hull_rule = [](std::string_view n) { return n == "HULL"; };
    CHECK(render::select_meshes(dm, 1.0f, 0, false, hull_rule).mesh_visible[0] == 0 &&
          render::select_meshes(dm, 1.0f, 0, false, hull_rule).mesh_visible[1] == 1);
    CHECK(render::select_meshes_all_lods(dm, 0, false, nullptr).damage_hidden == 0);
    CHECK(render::RendererDesc{}.hide_damage_decals && render::RendererDesc{}.damage_decal_rule == &render::default_hidden_mesh_rule);
    {
        const std::string decals[] = {"hp_m-c_blast"};  // the type's Damage_Decal (case differs)
        std::vector<uint8_t> mk = render::hidden_mesh_mask(dm, decals);
        CHECK(mk == (std::vector<uint8_t>{0, 1, 1, 0}));  // HP_X_BLAST is no decal of this type: shown
        CHECK(render::hidden_mesh_mask(dm, &render::default_hidden_mesh_rule) == (std::vector<uint8_t>{0, 1, 1, 1}));
        CHECK(render::set_hardpoint_destroyed(mk, dm, "HP_M-C_BLAST", true) == 1 && mk[1] == 0);   // destroyed: decal shown
        CHECK(render::set_hardpoint_destroyed(mk, dm, "HP_M-C_BLAST", false) == 1 && mk[1] == 1);  // repaired: hidden
        CHECK(render::set_hardpoint_destroyed(mk, dm, "NOPE", true) == 0);
    }
    // MP palette (B.3): 9 colours in GameConstants order, alpha 1.
    {
        const render::MpPalette p = render::default_mp_palette();
        CHECK(near_eq(p.color[0].x, 78.0f / 255.0f) && near_eq(p.color[0].z, 237.0f / 255.0f) && p.color[0].w == 1.0f);  // Blue
        CHECK(near_eq(p.color[1].x, 237.0f / 255.0f) && near_eq(p.color[8].y, 129.0f / 255.0f));                         // Red, Eight
        CHECK(near_eq(render::owner_team_color(9, p).x, p.color[0].x) && render::owner_team_color(7, p).w == 1.0f);
    }
    // Galactic camera (B.8): horizontal FOV atan(0.5) at 4:3, near 10, far 10000; [port: Gabriel] Hor+ above 4:3 - the
    // vertical FOV stays 4:3's at 16:9 and 32:9.
    {
        render::OrbitCamera gc;
        gc.fov_x = 1.0f;
        const float fy43 = render::fov_y_from_horizontal(std::atan(0.5f), 4.0f / 3.0f);
        for (const uint32_t w : {1200u, 1600u, 3200u}) {
            const render::ViewMatrices gv = render::make_galactic_view(gc, w, 900);
            CHECK(near_eq(gv.proj.m[1][1], 1.0f / std::tan(0.5f * fy43)));  // vertical scale = 4:3's at every aspect
            CHECK(near_eq(gv.proj.m[0][0] * static_cast<float>(w) / 900.0f, gv.proj.m[1][1]));
            const float zn = gv.proj.m[2][3] / gv.proj.m[2][2], zf = gv.proj.m[2][3] / (gv.proj.m[2][2] + 1.0f);
            CHECK(std::fabs(zn - 10.0f) < 1e-2f && std::fabs(zf - 10000.0f) < 5.0f);
        }
        CHECK(near_eq(render::kGalacticFovX, std::atan(0.5f)));
    }
    // Phase buckets (legacy docs/re/RENDER.md 1.3 order).
    CHECK(render::phase_bucket(materials::RenderPhase::None) == render::PhaseBucket::Opaque);
    CHECK(render::phase_bucket(materials::RenderPhase::Transparent) == render::PhaseBucket::Transparent);
    CHECK(render::phase_bucket(materials::RenderPhase::Heat) == render::PhaseBucket::Heat);
    CHECK(render::phase_bucket(materials::RenderPhase::TerrainMesh) < render::phase_bucket(materials::RenderPhase::Opaque));
    CHECK(render::phase_bucket(materials::RenderPhase::Shadow) < render::phase_bucket(materials::RenderPhase::Transparent));
    assets::MaterialRef mat;
    assets::MaterialParam np;
    np.name = "NormalTexture";
    np.type = assets::ParamType::Texture;
    np.texture = "n.dds";
    mat.params.push_back(np);
    CHECK(render::diffuse_texture_name(mat).empty());
    assets::MaterialParam bp = np;
    bp.name = "BaseTexture";
    bp.texture = "b.dds";
    mat.params.push_back(bp);
    CHECK(render::diffuse_texture_name(mat) == "b.dds");
}

void test_lighting() {
    using assets::Float3;
    render::DirLight sun;
    sun.direction = {0, 0, 1};
    sun.intensity = 1.0f;
    const render::SphMatrices m = render::sph_matrices(&sun, 1, {0, 0, 0});
    const Float3 up = render::sph_irradiance(m, {0, 0, 1}), side = render::sph_irradiance(m, {1, 0, 0}),
                 down = render::sph_irradiance(m, {0, 0, -1});
    // Order-2 SH of a clamped cosine: ~1 facing the light, ~0.09 at 90 degrees (true value 0), ~0 facing away.
    CHECK(up.x > 0.9f && up.x < 1.15f && near_eq(up.x, up.y) && near_eq(up.x, up.z));
    CHECK(side.x > 0.05f && side.x < 0.15f);
    CHECK(std::fabs(down.x) < 0.1f);
    const render::SphMatrices a = render::sph_matrices(nullptr, 0, {0.25f, 0.5f, 0.75f});
    const Float3 e = render::sph_irradiance(a, {0.3f, -0.4f, 0.866f});
    CHECK(near_eq(e.x, 0.25f) && near_eq(e.y, 0.5f) && near_eq(e.z, 0.75f));  // ambient is direction-independent
    for (size_t i = 0; i < 4; ++i)  // symmetric matrices: register rows == columns
        for (size_t j = 0; j < 4; ++j) {
            const float* ri = &m[i].x;
            const float* rj = &m[j].x;
            CHECK(near_eq(ri[j], rj[i]));
        }
    // Space default: fills off -> SPH_LIGHT_FILL is ambient only; SPH_LIGHT_ALL adds the sun.
    render::Lighting l = render::Lighting::space_default();
    l.set_sun_angles(0.0f, 0.0f);  // yaw 0, elevation 0 -> (0, -1, 0)
    CHECK(near_eq(l.sun.direction.x, 0) && near_eq(l.sun.direction.y, -1) && near_eq(l.sun.direction.z, 0));
    const render::SceneLightConstants s = render::scene_light_constants(l);
    const Float3 f1 = render::sph_irradiance(s.sph_fill, {0, -1, 0}), f2 = render::sph_irradiance(s.sph_fill, {0, 1, 0});
    CHECK(near_eq(f1.x, l.ambient.x) && near_eq(f2.x, l.ambient.x));
    const Float3 a1 = render::sph_irradiance(s.sph_all, {0, -1, 0}), a2 = render::sph_irradiance(s.sph_all, {0, 1, 0});
    CHECK(a1.x > a2.x + 0.4f * l.sun.intensity);
    materials::FrameCB cb{};
    render::fill_frame_lights(l, cb);
    CHECK(near_eq(cb.light0_vector.y, -1.0f) && near_eq(cb.light0_diffuse.x, l.sun.color.x * l.sun.intensity));
    CHECK(near_eq(cb.light0_specular.x, l.sun.specular.x * 2.0f * l.sun.intensity));
    // SH lighting contract: a FrameCB without SH under a lit scene fails the check; the renderer's single FrameCB
    // builder (every extras combination) carries SH; an unlit scene (all zero) passes either way.
    CHECK(!render::RendererCore::frame_cb_sh_ok(cb, l));
    {
        render::Renderer r0;  // frame_constants() needs no device
        r0.set_lighting(l);
        render::OrbitCamera oc;
        const render::ViewMatrices v = render::make_view(oc, 64, 64);
        for (uint32_t extras : {0u, 1u, 3u, 4u, 7u}) {
            materials::FrameCB fc{};
            render::renderer_core(r0).frame_constants(v, extras, fc);
            CHECK(render::RendererCore::frame_cb_sh_ok(fc, l));
            CHECK(std::memcmp(fc.sph_all, s.sph_all.data(), sizeof fc.sph_all) == 0 &&
                  std::memcmp(fc.sph_fill, s.sph_fill.data(), sizeof fc.sph_fill) == 0);
        }
        render::Lighting dark = l;
        dark.sun.intensity = dark.fill[0].intensity = dark.fill[1].intensity = 0.0f;
        dark.ambient = {0, 0, 0};
        CHECK(render::RendererCore::frame_cb_sh_ok(materials::FrameCB{}, dark));
        CHECK(render::renderer_core(r0).frame_cb_violations() == 0);
    }
}

// vis1 t01 (legacy docs/re/WEATHER_VISUALS.md §2 / §3): lightning-flash schedule, fog-plane alpha, the flash in the SH lighting.
void test_weather_fx() {
    using namespace alamo::render;
    {  // fog plane: start pulled toward end - 0.0001, end kept; fog off or alpha 0: unchanged
        Lighting l;
        l.fog_enabled = true;
        l.fog_start = 0.0f;
        l.fog_end = 3500.0f;
        apply_fog_plane_alpha(l, 0.3f);
        CHECK(std::fabs(l.fog_start - 0.3f * (3500.0f - 0.0001f)) < 1e-3f && l.fog_end == 3500.0f);
        Lighting a = l;
        apply_fog_plane_alpha(a, 0.0f);
        CHECK(a.fog_start == l.fog_start);
        Lighting off;
        off.fog_start = 100.0f;
        apply_fog_plane_alpha(off, 1.0f);
        CHECK(off.fog_start == 100.0f);
        Lighting full;
        full.fog_enabled = true;
        full.fog_start = 200.0f;
        full.fog_end = 1200.0f;
        apply_fog_plane_alpha(full, 1.0f);
        CHECK(std::fabs(full.fog_start - (1200.0f - 0.0001f)) < 1e-3f);
    }
    {  // L = 0: nothing ever flashes and no schedule is drawn
        LightningFlash f;
        for (int i = 0; i < 1000; ++i) f.step(0.0f);
        CHECK(f.light().intensity == 0.0f && f.wait_steps() == 0 && f.flash_steps() == 0);
    }
    for (const float L : {1.0f, 0.25f}) {  // the schedule: draw (no flash), flash steps, wait steps, draw again
        LightningFlash f(12345u);
        uint32_t flashes = 0, draws = 0, steps = 0;
        bool bounded = true, unit_dirs = true, strengths = true, order = true;
        for (; steps < 20000; ++steps) {
            const bool both_over = f.flash_steps() == 0 && f.wait_steps() == 0;
            const int32_t fl = f.flash_steps(), wt = f.wait_steps();
            f.step(L);
            if (both_over) {
                ++draws;
                order = order && f.light().intensity == 0.0f;  // the drawing step never flashes
                bounded = bounded && f.wait_steps() <= static_cast<int32_t>(500.0f * L) && f.flash_steps() <= static_cast<int32_t>(30.0f * L);
            } else if (fl > 0) {
                order = order && f.flash_steps() == fl - 1 && f.wait_steps() == wt;  // flashing comes before waiting
                const DirLight& d = f.light();
                const float len = std::sqrt(d.direction.x * d.direction.x + d.direction.y * d.direction.y + d.direction.z * d.direction.z);
                unit_dirs = unit_dirs && std::fabs(len - 1.0f) < 1e-4f;
                strengths = strengths && d.intensity >= 0.0f && d.intensity <= 0.5f * L && d.color.x == 1.0f;
                flashes += d.intensity > 0.0f ? 1u : 0u;
            } else {
                order = order && f.wait_steps() == wt - 1 && f.light().intensity == 0.0f;
            }
        }
        CHECK(bounded && unit_dirs && strengths && order && draws > 10 && flashes > 10);
    }
    {  // wall clock: 60 steps per second, at most 8 per call
        LightningFlash a(7u), b(7u);
        for (int i = 0; i < 60; ++i) a.advance(1.0f, 1.0 / 60.0);
        for (int i = 0; i < 60; ++i) b.step(1.0f);
        CHECK(a.wait_steps() == b.wait_steps() && a.flash_steps() == b.flash_steps());
        LightningFlash c(7u), d(7u);
        c.advance(1.0f, 10.0);
        for (int i = 0; i < 8; ++i) d.step(1.0f);
        CHECK(c.wait_steps() == d.wait_steps() && c.flash_steps() == d.flash_steps());
    }
    {  // the flash brightens the SH irradiance toward its direction; intensity 0 changes nothing
        Lighting l = Lighting::land_default();
        const SceneLightConstants before = scene_light_constants(l);
        l.flash.direction = {0, 0, 1};
        l.flash.intensity = 0.0f;
        const SceneLightConstants zero = scene_light_constants(l);
        CHECK(std::memcmp(&zero, &before, sizeof zero) == 0);
        l.flash.intensity = 0.4f;
        const SceneLightConstants lit = scene_light_constants(l);
        const assets::Float3 up{0, 0, 1};
        const assets::Float3 e0 = sph_irradiance(before.sph_fill, up), e1 = sph_irradiance(lit.sph_fill, up);
        const assets::Float3 a0 = sph_irradiance(before.sph_all, up), a1 = sph_irradiance(lit.sph_all, up);
        CHECK(e1.x > e0.x + 0.2f && e1.y > e0.y + 0.2f && e1.z > e0.z + 0.2f && a1.x > a0.x + 0.2f);
    }
    std::printf("weather fx (fog plane, lightning flash): OK\n");
}

void test_scene_color_format() {
    constexpr VkFormatFeatureFlags kAll = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                          VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                          VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    CHECK(render::pick_scene_color_format(kAll) == VK_FORMAT_R16G16B16A16_UNORM);
    CHECK(render::pick_scene_color_format(~VkFormatFeatureFlags{0}) == VK_FORMAT_R16G16B16A16_UNORM);
    CHECK(render::pick_scene_color_format(0) == VK_FORMAT_R8G8B8A8_UNORM);
    for (const VkFormatFeatureFlags missing : {VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT,
                                               VK_FORMAT_FEATURE_BLIT_SRC_BIT, VK_FORMAT_FEATURE_BLIT_DST_BIT})
        CHECK(render::pick_scene_color_format(kAll & ~missing) == VK_FORMAT_R8G8B8A8_UNORM);
}

void test_pipeline_keys() {
    VkFormat c = VK_FORMAT_UNDEFINED, d = VK_FORMAT_UNDEFINED;
    const uint8_t id = render::render_pass_id(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_D32_SFLOAT);
    CHECK(id != 0 && render::render_pass_formats(id, c, d) && c == VK_FORMAT_B8G8R8A8_UNORM && d == VK_FORMAT_D32_SFLOAT);
    const uint8_t id2 = render::render_pass_id(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_D32_SFLOAT);
    CHECK(id2 != 0 && id2 != id && render::render_pass_formats(id2, c, d) && c == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(render::render_pass_id(VK_FORMAT_R8_UNORM, VK_FORMAT_D32_SFLOAT) == 0 && !render::render_pass_formats(0, c, d));
    for (const VkFormat depth : {VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_UNDEFINED})  // the scene at 8x is the highest id of each kind
        for (const uint32_t samples : {1u, 8u}) {
            VkSampleCountFlagBits s{};
            const uint8_t scene = render::render_pass_id(VK_FORMAT_R16G16B16A16_UNORM, depth, samples);
            CHECK(scene != 0 && render::render_pass_formats(scene, c, d, s));
            CHECK(c == VK_FORMAT_R16G16B16A16_UNORM && d == depth && static_cast<uint32_t>(s) == samples);
        }
    CHECK(render::effect_key("Data\\Art\\Shaders\\MeshBumpColorize.fx") == "MESHBUMPCOLORIZE");
    {   // #1534 Map placements override team colours even for neutral planets.
        materials::MeshMaterial m{};
        m.colorization = {0.192f, 0.310f, 0.498f, 1.0f};
        render::detail::apply_team_color(m, render::effect_key("Data\\Art\\Shaders\\Planet.fx"), {1, 1, 1, 1});
        CHECK(m.colorization.x == 0.192f && m.colorization.y == 0.310f && m.colorization.z == 0.498f);
        render::detail::apply_team_color(m, render::effect_key("MeshBumpColorize.fx"), {1, 0, 0, 1});
        CHECK(m.colorization.x == 1 && m.colorization.y == 0 && m.colorization.z == 0);
    }
    {   // D.1 creation order without a file provider: the engine head ranks first, other names at size().
        render::EffectCache ec(nullptr);
        materials::MaterialEffect head, other;
        head.name = "STENCILDARKEN";
        other.name = "AAA_TEST";
        const uint32_t rh = ec.load_rank(head), ro = ec.load_rank(other);
        CHECK(rh < ro && ro == static_cast<uint32_t>(materials::EffectLoadOrder().size()));
    }
    // SPIR-V reflection of the hot-set bump VS: POSITION, NORMAL, TEXCOORD0, TANGENT, BINORMAL.
    const materials::ProgramLookup pl = materials::find_program("MeshBumpColorize");
    CHECK(pl.status == materials::ProgramStatus::Ok && pl.program.vs && pl.program.ps);
    if (pl.program.vs) {
        const std::vector<uint32_t> locs = render::spirv_input_locations(pl.program.vs->spirv);
        CHECK((locs == std::vector<uint32_t>{0, 1, 2, 3, 4}));
        CHECK(render::shader_blob_by_id(pl.program.vs->id) == pl.program.vs);
    }
    const materials::ProgramLookup ad = materials::find_program("MeshAdditive");
    if (ad.program.vs) CHECK((render::spirv_input_locations(ad.program.vs->spirv) == std::vector<uint32_t>{0, 2}));
    // PsoKey -> pipeline description (engine device defaults: cull BACK with CCW front faces).
    materials::PsoKey k = materials::resolve_pso(materials::engine_device_defaults());
    k.vs_id = pl.program.vs ? pl.program.vs->id : 0;
    k.ps_id = pl.program.ps ? pl.program.ps->id : 0;
    k.vertex_layout = materials::VertexLayout::NU2U3U3;
    k.render_pass = id;
    render::PipelineBuild b;
    std::string err;
    CHECK(render::pipeline_desc_from_key(k, VK_NULL_HANDLE, b, &err));
    CHECK(b.desc.raster.cull == VK_CULL_MODE_BACK_BIT && b.desc.raster.front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE);
    CHECK(b.attributes.size() == 5 && b.binding.stride == 64 && b.desc.depth_format == VK_FORMAT_D32_SFLOAT);
    CHECK(b.color == VK_FORMAT_B8G8R8A8_UNORM && b.desc.color_formats.size() == 1);
    k.blend_enable = 1;
    k.src_color = materials::BlendFactor::SrcAlpha;
    k.dst_color = materials::BlendFactor::One;
    k.stencil_enable = 1;
    k.front.pass_op = materials::StencilOp::IncrementAndWrap;
    k.cull = materials::CullMode::None;
    CHECK(render::pipeline_desc_from_key(k, VK_NULL_HANDLE, b, &err));
    CHECK(b.desc.blend.enable && b.desc.blend.src_color == VK_BLEND_FACTOR_SRC_ALPHA && b.desc.blend.dst_color == VK_BLEND_FACTOR_ONE);
    CHECK(b.desc.depth.stencil_test && b.desc.depth.front.passOp == VK_STENCIL_OP_INCREMENT_AND_WRAP);
    CHECK(b.desc.raster.cull == VK_CULL_MODE_NONE);
    k.render_pass = 0;
    CHECK(!render::pipeline_desc_from_key(k, VK_NULL_HANDLE, b, &err));
}

void test_ted() {
    auto put32 = [](std::vector<uint8_t>& v, uint32_t x) {
        for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
    };
    auto chunk = [&](uint32_t id, const std::vector<uint8_t>& payload, bool children) {
        std::vector<uint8_t> v;
        put32(v, id);
        put32(v, static_cast<uint32_t>(payload.size()) | (children ? 0x80000000u : 0u));
        v.insert(v.end(), payload.begin(), payload.end());
        return v;
    };
    auto mini_f = [&](std::vector<uint8_t>& v, uint8_t id, std::initializer_list<float> fs) {
        v.push_back(id);
        v.push_back(static_cast<uint8_t>(fs.size() * 4));
        for (float f : fs) {
            uint32_t u;
            std::memcpy(&u, &f, 4);
            put32(v, u);
        }
    };
    std::vector<uint8_t> rec;
    rec.push_back(0x14);
    rec.push_back(5);
    for (char ch : std::string("Test")) rec.push_back(static_cast<uint8_t>(ch));
    rec.push_back(0);
    mini_f(rec, 0x00, {0.5f, 0.6f, 0.7f});
    mini_f(rec, 0x05, {0.8f});
    mini_f(rec, 0x08, {1.5707963f});
    mini_f(rec, 0x0B, {0.0f});
    mini_f(rec, 0x04, {0.1f, 0.2f, 0.3f});
    mini_f(rec, 0x23, {0.0f});
    mini_f(rec, 0x11, {500.0f});
    mini_f(rec, 0x12, {100.0f});
    std::vector<uint8_t> list = chunk(6, rec, false);
    const std::vector<uint8_t> end = chunk(5, {}, false);
    list.insert(list.end(), end.begin(), end.end());
    std::vector<uint8_t> start = {0x25, 4, 0, 0, 0, 0};
    std::vector<uint8_t> envset = chunk(4, list, true);
    const std::vector<uint8_t> st = chunk(8, start, false);
    envset.insert(envset.end(), st.begin(), st.end());
    const std::vector<uint8_t> world = chunk(0x100, envset, true);
    const std::vector<uint8_t> file = chunk(1, world, true);
    render::MapEnvironments me;
    std::string err;
    CHECK(render::read_map_environments(file, me, &err));
    CHECK(me.space && me.environments.size() == 1 && me.start() && me.start()->name == "Test");
    if (me.start()) {
        const render::Environment& e = *me.start();
        CHECK(near_eq(e.light_color[0][1], 0.6f) && near_eq(e.intensity[0], 0.8f) && near_eq(e.bloom_strength, 0.0f));
        CHECK(near_eq(e.fog_start, 100.0f) && near_eq(e.fog_end, 500.0f));      // stored min / max
        CHECK(near_eq(e.intensity[1], 0.5f) && near_eq(e.bloom_cutoff, 0.9f));  // constructor defaults
        CHECK(near_eq(e.clear_color[0], 0.3f) && near_eq(e.clear_color[2], 1.0f));  // the TEE reader's own default
        const render::Lighting l = render::Lighting::from_environment(e, me.space);
        CHECK(near_eq(l.sun.direction.x, 1.0f) && near_eq(l.sun.direction.y, 0.0f, 1e-3f));  // yaw 90, elev 0 -> +X
        CHECK(l.fill[0].intensity == 0.0f && near_eq(l.ambient.z, 0.3f) && near_eq(l.sun.intensity, 0.8f));
    }
    std::vector<uint8_t> bad = file;
    bad.pop_back();
    CHECK(!render::read_map_environments(bad, me, &err));
    CHECK(render::map_path("_MP_SPACE_KUAT") == "DATA\\ART\\MAPS\\_MP_SPACE_KUAT.TED");
    const render::Lighting k = render::Lighting::space_default();
    CHECK(near_eq(k.sun.intensity, 0.646f) && near_eq(k.ambient.x, 0.027f) && k.fill[0].intensity == 0.0f);
    const render::Lighting endor = render::Lighting::land_default();
    CHECK(near_eq(endor.fill[1].intensity, 0.5f) && near_eq(endor.bloom_strength, 1.0f) && near_eq(k.bloom_strength, 1.0f));
}
// World CPU helpers: placement transform, cloud matrices, mirrored reflection camera, oblique clip plane.
void test_world() {
    {   // placement: the model's nose (-Y) along (cos yaw, sin yaw), times scale, then the stored position (0x3ac530)
        const float pos[3] = {10.0f, 20.0f, 5.0f}, rot[3] = {0.0f, 0.0f, 90.0f};
        const Mat3x4 m = terrain::placement_transform(pos, rot, 2.0f);
        const Float3 p = m.transform_point(Float3{0.0f, -1.0f, 0.0f});
        CHECK(near_eq(p.x, 10.0f, 1e-4f) && near_eq(p.y, 22.0f, 1e-4f) && near_eq(p.z, 5.0f, 1e-4f));
        const Float3 q = m.transform_point(Float3{0.0f, 0.0f, 1.0f});
        CHECK(near_eq(q.z, 7.0f, 1e-4f));
    }
    {   // CLOUD_TEX_U/V = (1/s,0,0,-ox/s), (0,1/s,0,-oy/s); update(): dt clamped to 1 s, offset += velocity dt
        materials::float4 u, v;
        render::WorldRenderer::cloud_matrices(500.0f, 100.0f, 50.0f, u, v);
        CHECK(near_eq(u.x, 0.002f) && u.y == 0.0f && near_eq(u.w, -0.2f) && near_eq(v.y, 0.002f) && near_eq(v.w, -0.1f));
        render::WorldRenderer w;
        w.update(2.5f);
        w.update(0.25f);
        CHECK(near_eq(w.water_time(), 1.25f) && near_eq(w.cloud_offset_x(), 6.25f) && near_eq(w.cloud_offset_y(), 6.25f));
    }
    {   // mirrored camera: P through the mirrored view == mirror(P) through the camera; eye mirrored; det -1
        render::OrbitCamera cam;
        cam.target = {100.0f, 200.0f, 0.0f};
        cam.yaw = -1.2f;
        cam.pitch = 0.6f;
        cam.distance = 400.0f;
        const render::ViewMatrices v = render::make_view(cam, 640, 480, 10.0f, 7000.0f);
        const float h = 12.0f;
        const render::ViewMatrices mv = render::WorldRenderer::mirrored_view(v, h);
        const render::Float4 a = mv.view_proj * render::Float4{130.0f, 260.0f, 40.0f, 1.0f};
        const render::Float4 b = v.view_proj * render::Float4{130.0f, 260.0f, 2.0f * h - 40.0f, 1.0f};
        CHECK(near_eq(a.x / a.w, b.x / b.w, 1e-4f) && near_eq(a.y / a.w, b.y / b.w, 1e-4f) && near_eq(a.z / a.w, b.z / b.w, 1e-5f));
        CHECK(near_eq(mv.eye.z, 2.0f * h - v.eye.z, 1e-3f) && near_eq(mv.eye.x, v.eye.x, 1e-3f));
        const auto& m = mv.view.m;
        const float det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                          m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
        CHECK(near_eq(det, -1.0f, 1e-4f));
        const render::Float4 e = mv.view * render::Float4{mv.eye.x, mv.eye.y, mv.eye.z, 1.0f};  // eye at the view origin
        CHECK(near_eq(e.x, 0.0f, 1e-2f) && near_eq(e.y, 0.0f, 1e-2f) && near_eq(e.z, 0.0f, 1e-2f));
        // Reflection clip (keep z >= h): above the plane in front -> 0 <= z <= w; below -> z < 0. x / y unchanged.
        render::ViewMatrices rc = mv;
        CHECK(render::WorldRenderer::clip_projection(rc, render::Float4{0.0f, 0.0f, 1.0f, -h}));
        const render::Float4 up = rc.view_proj * render::Float4{100.0f, 200.0f, h + 30.0f, 1.0f};
        const render::Float4 dn = rc.view_proj * render::Float4{100.0f, 200.0f, h - 30.0f, 1.0f};
        const render::Float4 up0 = mv.view_proj * render::Float4{100.0f, 200.0f, h + 30.0f, 1.0f};
        CHECK(up.z >= 0.0f && up.z <= up.w && dn.z < 0.0f);
        CHECK(near_eq(up.x / up.w, up0.x / up0.w, 1e-4f) && near_eq(up.y / up.w, up0.y / up0.w, 1e-4f));
        // The oblique matrix replaces the far plane by the plane through the camera's far frustum corner Q with
        // the largest clip-plane distance (it touches the original frustum only there). Points along the ray
        // to Q are therefore cut exactly at the far distance with far x1, and only at 8x far with the far plane
        // pushed out (WorldRenderer::kObliqueFarScale); the oblique near plane keeps cutting the other side.
        render::ViewMatrices fs = mv;
        CHECK(render::WorldRenderer::clip_projection(fs, render::Float4{0.0f, 0.0f, 1.0f, -h}, render::WorldRenderer::kObliqueFarScale));
        const float zf = 7000.0f;
        float cplane[3] = {0, 0, 0};  // the plane's xyz in view space (sign only): p_world . V^-1
        for (int j = 0; j < 3; ++j) cplane[j] = mv.view_inv.m[2][j];  // plane (0,0,1,-h): row 2 of V^-1
        const float qx = (cplane[0] > 0.0f ? 1.0f : -1.0f) / mv.proj.m[0][0], qy = (cplane[1] > 0.0f ? 1.0f : -1.0f) / mv.proj.m[1][1];
        auto along_q = [&](float t) { return mv.view_inv * render::Float4{qx * t, qy * t, -t, 1.0f}; };  // view ray to Q
        auto inside = [](const render::Float4& c) { return c.z >= 0.0f && c.z <= c.w; };
        const render::Float4 q99 = along_q(0.99f * zf), q120 = along_q(1.2f * zf), q900 = along_q(9.0f * zf);
        CHECK(q99.z > h && q120.z > h);  // on the kept side of the water plane
        const render::Float4 c99 = rc.view_proj * q99, c120 = rc.view_proj * q120, f99 = fs.view_proj * q99;
        const render::Float4 f120 = fs.view_proj * q120, f900 = fs.view_proj * q900;
        std::printf("oblique far plane along the far corner ray: z/w at 0.99 far %.4f (x1) %.4f (x8); 1.2 far %.4f (x1) %.4f (x8); "
                    "9 far %.4f (x8)\n",
                    c99.z / c99.w, f99.z / f99.w, c120.z / c120.w, f120.z / f120.w, f900.z / f900.w);
        CHECK(inside(c99) && inside(f99));    // in front of the far corner: kept by both
        CHECK(!inside(c120) && c120.z > c120.w);  // beyond the camera far: cut by the x1 oblique far plane ...
        CHECK(inside(f120));                      // ... kept once the far plane is pushed out
        CHECK(!inside(f900) && f900.z > f900.w);  // the pushed plane still cuts (beyond 8x far)
        // The pushed-out matrix keeps the oblique near plane: below the water clipped, above kept, near and far.
        const render::Float4 fup = fs.view_proj * render::Float4{100.0f, 200.0f, h + 30.0f, 1.0f};
        const render::Float4 fdn = fs.view_proj * render::Float4{100.0f, 200.0f, h - 30.0f, 1.0f};
        const render::Float4 qdn = fs.view_proj * render::Float4{q99.x, q99.y, 2.0f * h - q99.z, 1.0f};  // q99 mirrored below
        CHECK(inside(fup) && fdn.z < 0.0f && qdn.z < 0.0f);
        // Refraction clip (keep z <= h) with the real camera above the water.
        render::ViewMatrices fc = v;
        CHECK(render::WorldRenderer::clip_projection(fc, render::Float4{0.0f, 0.0f, -1.0f, h}));
        const render::Float4 below = fc.view_proj * render::Float4{100.0f, 200.0f, h - 30.0f, 1.0f};
        const render::Float4 above = fc.view_proj * render::Float4{100.0f, 200.0f, h + 30.0f, 1.0f};
        CHECK(below.z >= 0.0f && below.z <= below.w && above.z < 0.0f);
        // The eye on the kept side: no oblique plane (unchanged).
        render::ViewMatrices nc = v;
        CHECK(!render::WorldRenderer::clip_projection(nc, render::Float4{0.0f, 0.0f, 1.0f, -h}));
        CHECK(std::memcmp(&nc.proj, &v.proj, sizeof v.proj) == 0);
    }
    {   // tactical FOV: 55 degrees at 4:3, widened for 16:9
        CHECK(near_eq(render::tactical_fov_x(55.0f, 4.0f / 3.0f), 55.0f * 0.017453293f));
        CHECK(near_eq(render::tactical_fov_x(55.0f, 16.0f / 9.0f), 2.0f * std::atan(std::tan(27.5f * 0.017453293f) * 0.75f * 16.0f / 9.0f)));
    }
}

// GameTypeResolver precedence on a synthetic database: the map mode's model field along the whole variant
// chain first (an explicit field on the variant wins, a base's field of the map mode beats the variant's
// other-mode field), then the other mode's field, then Galactic_Model_Name; Scale_Factor from the first
// record of the chain that writes it; the first definition of a duplicated name wins; cycles terminate.
void test_type_resolution() {
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() /
                         ("alamo_render_types_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path x = tmp / "Data" / "XML";
    std::error_code ec;
    fs::create_directories(x, ec);
    auto write = [](const fs::path& p, const std::string& s) {
        std::ofstream f(p, std::ios::binary);
        f << s;
    };
    write(x / "GameObjectFiles.xml", "<Game_Object_Files><File>Types.xml</File><File>Later.xml</File></Game_Object_Files>");
    write(x / "Types.xml",
          "<Objects>"
          "<Unit Name=\"Base\"><Land_Model_Name>base_land.alo</Land_Model_Name><Space_Model_Name>base_space.alo</Space_Model_Name>"
          "<Galactic_Model_Name>base_gal.alo</Galactic_Model_Name><Scale_Factor>2.0</Scale_Factor></Unit>"
          "<Unit Name=\"Var_Space\"><Variant_Of_Existing_Type>Base</Variant_Of_Existing_Type>"
          "<Space_Model_Name>var_space.alo</Space_Model_Name><Scale_Factor>1.0</Scale_Factor></Unit>"
          "<Unit Name=\"Var_Land\"><Variant_Of_Existing_Type>Base</Variant_Of_Existing_Type><Land_Model_Name>var_land.alo</Land_Model_Name></Unit>"
          "<Unit Name=\"Var_Var\"><Variant_Of_Existing_Type>Var_Space</Variant_Of_Existing_Type></Unit>"
          "<Unit Name=\"Space_Only\"><Space_Model_Name>only_space.alo</Space_Model_Name></Unit>"
          "<Unit Name=\"Gal_Only\"><Galactic_Model_Name>only_gal.alo</Galactic_Model_Name><Scale_Factor>-3</Scale_Factor></Unit>"
          "<Unit Name=\"Loop_A\"><Variant_Of_Existing_Type>Loop_B</Variant_Of_Existing_Type></Unit>"
          "<Unit Name=\"Loop_B\"><Variant_Of_Existing_Type>Loop_A</Variant_Of_Existing_Type><Land_Model_Name>loop.alo</Land_Model_Name></Unit>"
          "<Unit Name=\"No_Model\"/>"
          "</Objects>");
    write(x / "Later.xml", "<Objects><Unit Name=\"BASE\"><Land_Model_Name>duplicate.alo</Land_Model_Name></Unit></Objects>");
    write(x / "GameConstants.xml", "<GameConstants><Water_Render_Target_Resolution>256</Water_Render_Target_Resolution>"
                                   "<Water_Clip_Plane_Offset>1.5</Water_Clip_Plane_Offset></GameConstants>");
    {
        DirectoryProvider dp(path_to_utf8(tmp));
        data::GameDatabase db;
        (void)db.load(dp);  // no GameConstants / other lists: false, the objects still load
        render::GameTypeResolver r(db);
        auto model = [&](const char* type, bool space) { return r.model_of(type, space); };
        auto scale = [&](const char* type) {
            terrain::ResolvedType t;
            return r.resolve(alamo::name_crc(type), false, t) ? t.scale_factor : -1.0f;
        };
        CHECK(model("Base", false) == "base_land.alo" && model("Base", true) == "base_space.alo");
        CHECK(model("Var_Space", true) == "var_space.alo");    // the variant's own field of the map mode
        CHECK(model("Var_Space", false) == "base_land.alo");   // the base's land field beats the variant's space field
        CHECK(model("Var_Land", false) == "var_land.alo" && model("Var_Land", true) == "base_space.alo");
        CHECK(model("Var_Var", true) == "var_space.alo" && model("Var_Var", false) == "base_land.alo");  // two levels
        // #2262 (0x375380): the mode's own field only - no model of another mode.
        CHECK(model("Space_Only", true) == "only_space.alo" && model("Space_Only", false).empty());
        CHECK(model("Loop_A", true).empty() && model("Gal_Only", false).empty() && model("Gal_Only", true).empty());
        CHECK(model("Loop_A", false) == "loop.alo");           // cycle terminates, the base's field found
        CHECK(model("No_Model", false).empty() && model("Unknown_Type", false).empty());
        terrain::ResolvedType t;
        CHECK(!r.resolve(alamo::name_crc("Unknown_Type"), false, t) && r.resolve(alamo::name_crc("No_Model"), false, t));
        CHECK(scale("Base") == 2.0f && scale("Var_Space") == 1.0f && scale("Var_Land") == 2.0f && scale("Var_Var") == 1.0f);
        CHECK(scale("Gal_Only") == 1.0f);  // invalid Scale_Factor -> 1
        // mcx4 t15 (legacy docs/re/TERRAIN_WATER_POST.md, the reflection pass): the water render target and clip plane come from
        // GameConstants.
        // ledger: verifies GameConstants.Water_Render_Target_Resolution
        // ledger: verifies GameConstants.Water_Clip_Plane_Offset
        const terrain::WaterOptions wo = r.water_options();
        CHECK(wo.render_target_resolution == 256 && wo.clip_plane_offset == 1.5f);
        std::printf("type resolution: Var_Space land %s / space %s, Var_Land space %s, duplicate BASE -> %s\n",
                    model("Var_Space", false).c_str(), model("Var_Space", true).c_str(), model("Var_Land", true).c_str(),
                    model("Base", false).c_str());
    }
    fs::remove_all(tmp, ec);
}

// Hot-set / FF CLOUD_TEXTURE slots: a sampler with the CLOUD_TEXTURE semantic and no material texture is
// bound to the world's cloud texture; a slot holding a material texture or another semantic is not.
void test_cloud_slots() {
    materials::ResolvedPass p;
    materials::SamplerBinding base, cloud, fow;
    base.slot = 0;
    base.texture_param = "BaseTexture";
    cloud.slot = 1;
    cloud.texture_param = "m_cloudTexture";
    cloud.texture_semantic = "CLOUD_TEXTURE";
    fow.slot = 2;
    fow.texture_semantic = "FOW_TEXTURE";
    p.samplers = {base, cloud, fow};
    const int none[4] = {0, -1, -1, -1}, bound[4] = {0, 3, -1, -1};
    CHECK(render::RendererCore::cloud_texture_slots(p, none) == 0x2);
    CHECK(render::RendererCore::cloud_texture_slots(p, bound) == 0);  // a material texture in the slot wins
    p.samplers[1].texture_semantic = "cloud_texture";             // semantics compare case-insensitively
    CHECK(render::RendererCore::cloud_texture_slots(p, none) == 0x2);
}

// cu8f t05 (CU8F_T03_T05_RE §2.1 / §2.2): the particle scene wind. Land = speed x (cos w, sin w, 0) of the start
// environment (0 deg = +X, 90 deg = +Y); no environment = the ctor default (0 deg, 2.0); space = zero.
void test_scene_wind() {
    terrain::MapData m;
    m.terrain.present = true;  // land
    Float3 w = render::scene_wind(m);
    CHECK(near_eq(w.x, 2.0f) && near_eq(w.y, 0.0f) && w.z == 0.0f);
    terrain::Environment a, b;
    a.wind_direction_deg = 0.0f;
    a.wind_speed = 7.0f;
    b.wind_direction_deg = 90.0f;
    b.wind_speed = 10.0f;
    m.environments.environments = {a, b};
    m.environments.start_index = 1;
    w = render::scene_wind(m);
    CHECK(std::fabs(w.x) < 1e-4f && near_eq(w.y, 10.0f) && w.z == 0.0f);
    m.environments.start_index = 0;
    w = render::scene_wind(m);
    CHECK(near_eq(w.x, 7.0f) && std::fabs(w.y) < 1e-4f);
    m.terrain.present = false;  // space: never written
    w = render::scene_wind(m);
    CHECK(w.x == 0.0f && w.y == 0.0f && w.z == 0.0f);
    // the wind of the environment Set_New_Environment made active (index form; clamped to n - 1), space zero.
    m.terrain.present = true;
    m.environments.start_index = 0;
    w = render::scene_wind(m, 1);
    CHECK(std::fabs(w.x) < 1e-4f && near_eq(w.y, 10.0f));
    w = render::scene_wind(m, 0);
    CHECK(near_eq(w.x, 7.0f) && std::fabs(w.y) < 1e-4f);
    w = render::scene_wind(m, 9);  // clamped to the last environment
    CHECK(std::fabs(w.x) < 1e-4f && near_eq(w.y, 10.0f));
    CHECK(render::active_environment(m, 9) == &m.environments.environments[1] && render::active_environment(m, 0) == &m.environments.environments[0]);
    m.terrain.present = false;
    w = render::scene_wind(m, 1);
    CHECK(w.x == 0.0f && w.y == 0.0f && w.z == 0.0f);
    terrain::MapData none;
    CHECK(render::active_environment(none, 0) == nullptr);
    none.terrain.present = true;
    w = render::scene_wind(none, 3);  // land without environments: the record ctor default
    CHECK(near_eq(w.x, 2.0f) && w.z == 0.0f);
    // A scene without a map has no environment to switch to.
    render::MapScene empty;
    CHECK(!empty.set_environment(1) && empty.environment_index() == 0 && empty.environment() == nullptr);
    // WorldRenderer::set_clouds before init: scale / velocity only (the offset keeps accumulating from there).
    render::WorldRenderer world;
    world.update(1.0f);  // default velocity (5, 5)
    terrain::CloudParams cp;
    cp.scale = 800.0f;
    cp.velocity[0] = 1.0f;
    cp.velocity[1] = -2.0f;
    cp.texture = "W_Clouds01.tga";
    world.set_clouds(cp);
    world.update(1.0f);
    CHECK(near_eq(world.cloud_scale(), 800.0f) && near_eq(world.cloud_velocity_x(), 1.0f) && near_eq(world.cloud_velocity_y(), -2.0f));
    CHECK(near_eq(world.cloud_offset_x(), 6.0f) && near_eq(world.cloud_offset_y(), 3.0f) && world.cloud_texture_name() == nullptr);
}

// The scene constructor's lights (0x272100 [H]): a white sun at 0.5 from yaw 0 / elevation 45 degrees and two bluish fills.
bool is_scene_default(const render::Lighting& l) {
    const Float3 d = render::light_direction(0.0f, 0.7853982f);
    bool ok = near_eq(l.sun.intensity, 0.5f) && near_eq(l.sun.color.x, 1.0f) && near_eq(l.sun.color.z, 1.0f) &&
              near_eq(l.sun.specular.y, 1.0f) && near_eq(l.sun.direction.x, d.x) && near_eq(l.sun.direction.y, d.y) &&
              near_eq(l.sun.direction.z, d.z) && l.ambient.x == 0.0f && l.ambient.z == 0.0f;
    const float yaw[2] = {2.0943951f, 3.6651914f};
    for (int i = 0; i < 2; ++i) {
        const Float3 f = render::light_direction(yaw[i], -0.1745329f);
        ok = ok && near_eq(l.fill[i].intensity, 1.0f) && near_eq(l.fill[i].color.x, 0.25f) && near_eq(l.fill[i].color.y, 0.25f) &&
             near_eq(l.fill[i].color.z, 0.5f) && l.fill[i].specular.x == 0.0f && near_eq(l.fill[i].direction.x, f.x) &&
             near_eq(l.fill[i].direction.y, f.y) && near_eq(l.fill[i].direction.z, f.z);
    }
    return ok && l.bloom_strength == 0.0f && near_eq(l.clear_color.z, 0.7f) && !l.fog_enabled && !l.space && l.skydome[0].empty() && l.skydome[1].empty();
}

// A map without an environment is lit by the scene's default; a map's own environment is used as it is.
void test_scene_without_environment() {
    CHECK(is_scene_default(render::Lighting::engine_default()));
    terrain::MapData space, land;
    space.playable.present = space.playable.has_outer_box = space.playable.has_box = true;
    terrain::Terrain& t = land.terrain;
    t.present = true;
    t.width = t.height = t.header.width = t.header.height = 32;
    t.heights.assign(32 * 32, 0);
    t.material.assign(32 * 32, 0);
    t.brightness.assign(32 * 32, 0xFF);
    test::MemoryFiles files;
    const auto add = [&files](std::string_view path, const terrain::MapData& m) {
        const std::vector<uint8_t> b = terrain::write_ted(m);
        files.add(path, std::string_view(reinterpret_cast<const char*>(b.data()), b.size()));
    };
    add(render::map_path("SPACE_BARE"), space);
    add(render::map_path("LAND_BARE"), land);
    terrain::Environment e;
    e.name = "Own";
    e.light_color[1][0] = 0.9f;
    e.intensity[1] = 0.7f;
    e.ambient[2] = 0.3f;
    e.bloom_strength = 0.6f;
    space.environments.environments.push_back(e);
    land.environments.environments.push_back(e);
    add(render::map_path("SPACE_OWN"), space);
    add(render::map_path("LAND_OWN"), land);
    for (const char* mode : {"SPACE", "LAND"}) {
        std::string err;
        render::MapScene bare, own;
        CHECK(bare.load(files, std::string(mode) + "_BARE", nullptr, serial_for, &err));
        CHECK(bare.environment() == nullptr && is_scene_default(bare.lighting()));
        CHECK(own.load(files, std::string(mode) + "_OWN", nullptr, serial_for, &err));
        const render::Lighting& l = own.lighting();
        CHECK(l.environment == "Own" && near_eq(l.fill[0].color.x, 0.9f) && near_eq(l.fill[0].intensity, 0.7f) &&
              near_eq(l.ambient.z, 0.3f) && near_eq(l.bloom_strength, 0.6f) && near_eq(l.sun.intensity, 0.75f));
        if (!err.empty()) std::printf("  %s: %s\n", mode, err.c_str());
    }
}

// cu8g t03 (real data): MapScene::set_environment before start() switches the active environment of a loaded land map:
// lighting(), environment() and scene_wind() follow it; out of range clamps; the same index changes nothing.
void test_scene_environment_real() {
    const char* data = std::getenv("ALAMO_FOC_DATA");
    const std::string root = data ? data : "";
    if (root.empty()) {
        std::printf("scene environment: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    render::MapScene scene;
    CHECK(scene.load(*files, "_MP_LAND_ENDOR", nullptr, serial_for, &err));  // 4 environments (CU8G_T02_ENV_PICK_RE §7)
    const std::vector<terrain::Environment>& envs = scene.map().environments.environments;
    std::printf("scene environment: %zu environments, start %u\n", envs.size(), scene.environment_index());
    CHECK(envs.size() >= 2 && !scene.space());
    if (envs.empty()) return;
    const uint32_t n = static_cast<uint32_t>(envs.size());
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t before = scene.environment_index();
        CHECK(scene.set_environment(i) == (i != before));
        CHECK(scene.environment_index() == i && scene.environment() == &envs[i]);
        CHECK(!scene.set_environment(i));  // already active
        const std::array<float, 3> wv = envs[i].wind_vector();
        const Float3 w = scene.scene_wind();
        CHECK(near_eq(w.x, wv[0]) && near_eq(w.y, wv[1]) && w.z == 0.0f);
        const render::Lighting l = render::Lighting::from_environment(envs[i], false);
        CHECK(near_eq(scene.lighting().sun.intensity, l.sun.intensity) && near_eq(scene.lighting().fog_start, l.fog_start) &&
              scene.lighting().fog_enabled == l.fog_enabled && scene.lighting().skydome[0] == l.skydome[0]);
    }
    scene.set_environment(n + 5);
    CHECK(scene.environment_index() == n - 1);
    // #328: the start view is TacticalCameras.xml Land_Mode's (Pitch_Default 50, Distance_Max 460, Fov_Default 55), not the
    // map's 0x10C / 0x103 camera values: retail's load end (0x2cee30(., ., 1), 0x2d0600(., 1.0, 1)) overwrites them.
    const terrain::CameraBlock& tc = scene.map().tactical_camera;
    const render::OrbitCamera cam = scene.tactical_camera(4.0f / 3.0f);
    std::printf("start camera (#328): 0x10C %d (03 %.0f, 12 %.0f, 14 %.0f, 15 %.0f) -> pitch %.1f, distance %.0f, fov_x %.1f\n",
                tc.present ? 1 : 0, tc.f32_or(0x03, 0), tc.f32_or(0x12, 0), tc.f32_or(0x14, 0), tc.f32_or(0x15, 0),
                cam.pitch * 57.29578f, cam.distance, cam.fov_x * 57.29578f);
    CHECK(tc.present && near_eq(cam.pitch, 50.0f * 0.017453293f) && near_eq(cam.distance, 460.0f) &&
          near_eq(cam.fov_x, 55.0f * 0.017453293f) && near_eq(cam.yaw, -1.5707963f));
    CHECK(near_eq(scene.tactical_camera(4.0f / 3.0f, 900.0f).distance, 900.0f));  // the caller's override still wins
}

void test_png() {
    const uint8_t iend[] = {'I', 'E', 'N', 'D'};
    CHECK(alamo::crc32(iend, sizeof iend) == 0xAE426082u);
    const char* wiki = "Wikipedia";
    CHECK(render::adler32({reinterpret_cast<const uint8_t*>(wiki), 9}) == 0x11E60398u);

    // Deferred-modulo adler32 (> 5552 bytes + non-canonical initial seeds must match exact 64-bit reference).
    {
        auto ref_adler = [](std::span<const uint8_t> data, uint32_t seed) -> uint32_t {
            uint64_t a = (seed & 0xFFFFu) % 65521u;
            uint64_t b = (seed >> 16) % 65521u;
            for (uint8_t x : data) {
                a = (a + x) % 65521u;
                b = (b + a) % 65521u;
            }
            return static_cast<uint32_t>((b << 16) | a);
        };
        std::vector<uint8_t> all_ff(20000, 0xFF);
        for (uint32_t seed : {1u, 0u, 0xFFFFFFFFu, 0xFFFEFFFFu, 0x12345678u}) {
            CHECK(render::adler32(all_ff, seed) == ref_adler(all_ff, seed));
            CHECK(render::adler32({}, seed) == ref_adler({}, seed));
        }
        // Incremental chaining across unaligned splits matches single-pass.
        const uint32_t whole = render::adler32(all_ff, 0xFFFFFFFFu);
        uint32_t split = render::adler32(std::span<const uint8_t>(all_ff).subspan(0, 5553), 0xFFFFFFFFu);
        split = render::adler32(std::span<const uint8_t>(all_ff).subspan(5553, 7777), split);
        split = render::adler32(std::span<const uint8_t>(all_ff).subspan(5553 + 7777), split);
        CHECK(split == whole);
    }

    std::vector<uint8_t> px(3 * 2 * 4);
    for (size_t i = 0; i < px.size(); ++i) px[i] = static_cast<uint8_t>(i * 7);
    const std::vector<uint8_t> f = render::encode_png_rgba(3, 2, px);
    CHECK(f.size() > 8 + 25 + 12);
    CHECK(f[0] == 0x89 && f[1] == 'P' && f[12] == 'I' && f[13] == 'H');
    // Walk the chunks: CRCs valid (verifies local slice-by-8 CRC matches alamo::crc32), IDAT = zlib header + one stored block.
    auto check_chunks = [](const std::vector<uint8_t>& png, uint8_t expect_ctype, std::vector<uint8_t>* out_idat = nullptr) {
        CHECK(png.size() > 8 + 25 + 12);
        CHECK(png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');
        size_t pos = 8;
        bool saw_ihdr = false, saw_iend = false;
        if (out_idat) out_idat->clear();
        while (pos + 12 <= png.size()) {
            const uint32_t len = (uint32_t(png[pos]) << 24) | (uint32_t(png[pos + 1]) << 16) |
                                 (uint32_t(png[pos + 2]) << 8) | png[pos + 3];
            if (pos + 12 + len > png.size()) {
                CHECK(false);
                return;
            }
            const std::span<const uint8_t> typed(png.data() + pos + 4, len + 4);
            const size_t c = pos + 8 + len;
            const uint32_t crc = (uint32_t(png[c]) << 24) | (uint32_t(png[c + 1]) << 16) |
                                 (uint32_t(png[c + 2]) << 8) | png[c + 3];
            CHECK(alamo::crc32(typed.data(), typed.size()) == crc);
            if (!std::memcmp(png.data() + pos + 4, "IHDR", 4)) {
                saw_ihdr = true;
                CHECK(len == 13 && png[pos + 8 + 8] == 8 && png[pos + 8 + 9] == expect_ctype);
            }
            if (!std::memcmp(png.data() + pos + 4, "IDAT", 4) && out_idat)
                out_idat->insert(out_idat->end(), png.begin() + static_cast<std::ptrdiff_t>(pos + 8),
                                 png.begin() + static_cast<std::ptrdiff_t>(pos + 8 + len));
            if (!std::memcmp(png.data() + pos + 4, "IEND", 4)) saw_iend = true;
            pos = c + 4;
        }
        CHECK(saw_ihdr && saw_iend && pos == png.size());
    };
    std::vector<uint8_t> idat;
    check_chunks(f, 6, &idat);
    CHECK(idat.size() == 2 + 5 + 2 * (1 + 12) + 4);
    if (idat.size() == 2 + 5 + 26 + 4) {
        CHECK(idat[0] == 0x78 && ((idat[0] << 8) | idat[1]) % 31 == 0);
        CHECK(idat[2] == 1 && idat[3] == 26 && idat[4] == 0 && idat[5] == static_cast<uint8_t>(~26));
        CHECK(idat[7] == 0 && idat[8] == px[0] && idat[7 + 13] == 0 && idat[7 + 14] == px[12]);
    }

    // Multi-block stored RGBA (> 65535 raw bytes) round-trips cleanly with valid slice-by-8 CRC.
    {
        const uint32_t mw = 200, mh = 100;  // 80100 raw bytes -> 2 stored deflate blocks
        std::vector<uint8_t> mpx(mw * mh * 4);
        for (size_t i = 0; i < mpx.size(); ++i) mpx[i] = static_cast<uint8_t>((i * 37 + 13) & 0xFFu);
        const std::vector<uint8_t> mf = render::encode_png_rgba(mw, mh, mpx);
        check_chunks(mf, 6);
        assets::TextureAsset tex;
        std::string err;
        CHECK(assets::decode_png_no_mips(mf, tex, &err));
        CHECK(tex.width == mw && tex.height == mh && tex.mip_levels == 1 && tex.data.size() == mpx.size());
        for (size_t i = 0; i < mw * mh; ++i) {
            CHECK(tex.data[i * 4 + 2] == mpx[i * 4 + 0] && tex.data[i * 4 + 1] == mpx[i * 4 + 1] &&
                  tex.data[i * 4 + 0] == mpx[i * 4 + 2] && tex.data[i * 4 + 3] == mpx[i * 4 + 3]);
        }
    }

    // Compressed 24-bit RGB from RGBA: invalid inputs (including 64-bit wraparound dimensions), edge dimensions, determinism, noise fallback, compression ratio.
    CHECK(render::encode_png_rgba(0x80000000u, 0x80000000u, {}).empty());
    CHECK(render::encode_png_rgb_from_rgba(0x80000000u, 0x80000000u, {}).empty());
    CHECK(render::encode_png_rgb_from_rgba(0, 4, {}).empty());
    CHECK(render::encode_png_rgb_from_rgba(4, 0, {}).empty());
    CHECK(render::encode_png_rgb_from_rgba(2, 2, px).empty());  // wrong span size

    auto check_rgb_roundtrip = [&](uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba) -> std::vector<uint8_t> {
        const std::vector<uint8_t> png1 = render::encode_png_rgb_from_rgba(w, h, rgba);
        const std::vector<uint8_t> png2 = render::encode_png_rgb_from_rgba(w, h, rgba);
        CHECK(!png1.empty() && png1 == png2);  // strict byte determinism
        check_chunks(png1, 2);
        assets::TextureAsset full, nomip;
        std::string err;
        CHECK(assets::decode_png(png1, full, &err));
        CHECK(assets::decode_png_no_mips(png1, nomip, &err));
        CHECK(full.width == w && full.height == h && nomip.width == w && nomip.height == h && nomip.mip_levels == 1);
        CHECK(nomip.data.size() == static_cast<size_t>(w) * h * 4);
        CHECK(std::memcmp(full.data.data(), nomip.data.data(), nomip.data.size()) == 0);
        for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
            if (nomip.data[i * 4 + 2] != rgba[i * 4 + 0] || nomip.data[i * 4 + 1] != rgba[i * 4 + 1] ||
                nomip.data[i * 4 + 0] != rgba[i * 4 + 2] || nomip.data[i * 4 + 3] != 255) {
                CHECK(false);
                break;
            }
        }
        return png1;
    };

    // Edge dimensions: 1x1, 1x7, 7x1, 13x17.
    for (auto [ew, eh] : std::array<std::pair<uint32_t, uint32_t>, 4>{{{1, 1}, {1, 7}, {7, 1}, {13, 17}}}) {
        std::vector<uint8_t> epx(static_cast<size_t>(ew) * eh * 4);
        for (size_t i = 0; i < epx.size(); ++i) epx[i] = static_cast<uint8_t>((i * 53 + 17) & 0xFFu);
        (void)check_rgb_roundtrip(ew, eh, epx);
    }

    // Incompressible random noise: triggers stored-block fallback and stays strictly smaller than RGBA stored PNG.
    {
        const uint32_t nw = 127, nh = 89;
        std::vector<uint8_t> noise(static_cast<size_t>(nw) * nh * 4);
        uint32_t rng = 0xC0FFEE11u;
        for (uint8_t& b : noise) {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            b = static_cast<uint8_t>(rng >> 24);
        }
        const std::vector<uint8_t> rgb_png = check_rgb_roundtrip(nw, nh, noise);
        const std::vector<uint8_t> rgba_png = render::encode_png_rgba(nw, nh, noise);
        const size_t rgb_raw = static_cast<size_t>(nh) * (1 + static_cast<size_t>(nw) * 3);
        const size_t max_stored_rgb_png = 8 + 25 + 12 + (2 + ((rgb_raw + 65534) / 65535) * 5 + rgb_raw + 4) + 12;
        CHECK(rgb_png.size() <= max_stored_rgb_png && rgb_png.size() < rgba_png.size());
    }

    // Realistic synthetic UI + 3D scene image (1920x1080): compression ratio >= 4x vs raw RGBA.
    {
        const uint32_t sw = 1920, sh = 1080;
        std::vector<uint8_t> scene(static_cast<size_t>(sw) * sh * 4, 255);
        for (uint32_t y = 0; y < sh; ++y) {
            for (uint32_t x = 0; x < sw; ++x) {
                uint8_t r = 0, g = 0, b = 0;
                if (y >= sh - 180) {
                    // Bottom command bar UI panel with bevelled button cells.
                    const bool border = (y == sh - 180) || (x % 96 < 2) || ((y - (sh - 180)) % 60 < 2);
                    r = border ? 140 : 28;
                    g = border ? 170 : 38;
                    b = border ? 210 : 54;
                } else if (x < 240 && y < 240) {
                    // Top-left minimap frame.
                    const bool grid = (x % 32 == 0) || (y % 32 == 0);
                    r = grid ? 45 : 14;
                    g = grid ? 95 : 26;
                    b = grid ? 70 : 22;
                } else {
                    // Space/nebula gradient + ships/stars.
                    r = static_cast<uint8_t>(10 + (x * 40) / sw);
                    g = static_cast<uint8_t>(14 + (y * 36) / sh);
                    b = static_cast<uint8_t>(26 + ((x + y) * 55) / (sw + sh));
                    if (((x * 73u + y * 151u) & 255u) == 0u) r = g = b = 235;
                    if (x >= 700 && x < 1220 && y >= 320 && y < 620) {
                        // Textured hull block with subtle panel shading.
                        const uint32_t panel = ((x - 700) / 16 + (y - 320) / 12) & 7u;
                        r = static_cast<uint8_t>(110 + panel * 6);
                        g = static_cast<uint8_t>(116 + panel * 6);
                        b = static_cast<uint8_t>(128 + panel * 5);
                    }
                }
                const size_t idx = (static_cast<size_t>(y) * sw + x) * 4;
                scene[idx + 0] = r;
                scene[idx + 1] = g;
                scene[idx + 2] = b;
                scene[idx + 3] = static_cast<uint8_t>((x + y) & 0xFFu);  // alpha must be dropped
            }
        }
        const auto t0 = std::chrono::steady_clock::now();
        const std::vector<uint8_t> comp = render::encode_png_rgb_from_rgba(sw, sh, scene);
        const auto t1 = std::chrono::steady_clock::now();
        assets::TextureAsset nomip;
        std::string err;
        CHECK(!comp.empty() && assets::decode_png_no_mips(comp, nomip, &err));
        const auto t2 = std::chrono::steady_clock::now();
        CHECK(nomip.width == sw && nomip.height == sh && nomip.mip_levels == 1 && nomip.data.size() == scene.size());
        for (size_t i = 0; i < static_cast<size_t>(sw) * sh; ++i) {
            if (nomip.data[i * 4 + 2] != scene[i * 4 + 0] || nomip.data[i * 4 + 1] != scene[i * 4 + 1] ||
                nomip.data[i * 4 + 0] != scene[i * 4 + 2] || nomip.data[i * 4 + 3] != 255) {
                CHECK(false);
                break;
            }
        }
        const double ratio = static_cast<double>(scene.size()) / static_cast<double>(comp.size());
        const double enc_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double dec_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
        std::printf("png rgb 1920x1080: %zu -> %zu bytes (%.2fx vs RGBA, enc %.1f ms, dec_no_mips %.1f ms)\n",
                    scene.size(), comp.size(), ratio, enc_ms, dec_ms);
        CHECK(ratio >= 4.0);
    }

    // write_png_rgb_from_rgba round-trip to disk.
    {
        const std::string path = ::alamo::test::artifact_dir() + "/test_png_rgb.png";
        std::filesystem::create_directories(::alamo::test::artifact_dir());
        CHECK(render::write_png_rgb_from_rgba(path, 3, 2, px));
        std::vector<uint8_t> disk;
        CHECK(alamo::read_host_file(path, disk));
        CHECK(disk == render::encode_png_rgb_from_rgba(3, 2, px));
        std::error_code ec;
        std::filesystem::remove(alamo::long_path(alamo::path_from_utf8(path)), ec);
    }
}

}  // namespace test_render_t

using namespace test_render_t;


// Hardpoint plumbing (hardpoints.hpp): XML record, mesh -> bone map, effects, per-instance visibility composition.
// bkx1 t05 (BKX1_RENDER_RE §1 [H]): the SimpleSpace engine glow rule. Proxy groups by name prefix
// (pe engines, pte turbo engines, pi ion stun; case-insensitive); G = pte while TURBO is active, else pe, the other group
// hidden; engines off without a timer (a destroyed engine hard point) hide G; a timed disable keeps G with the flicker
// tint (in [0, 0.2], 1.0 over 0.1 s at the last frame); online: brightness 0.8 v / V + 0.2; ion stun shows pi; dying hides
// pe and pte; a unit without the rule (no SimpleSpace locomotor) is left alone.
void test_engine_glow() {
    using render::EngineGlow;
    CHECK(render::particle_glow_group("pe_StarDestroyerEngines") == render::kGlowPe);
    CHECK(render::particle_glow_group("PTE_turbo") == render::kGlowPte);
    CHECK(render::particle_glow_group("pi_ion_sparks") == render::kGlowPi);
    CHECK(render::particle_glow_group("p_smoke") == 0 && render::particle_glow_group("") == 0 &&
          render::particle_glow_group("engine") == 0);
    const uint8_t unit = render::kEngineGlowUnit;
    CHECK(!render::engine_glow(0, 0, 1.0f, false, false).applies);
    const EngineGlow on = render::engine_glow(unit, 0, 0.5f, false, false);
    CHECK(on.applies && on.show == render::kGlowPe && on.hide == (render::kGlowPte | render::kGlowPi) && on.tint_group == render::kGlowPe);
    CHECK(std::fabs(on.tint - 0.6f) < 1e-6f);
    CHECK(render::engine_glow(unit, 0, 3.0f, false, false).tint == 1.0f);  // clamped
    const EngineGlow turbo = render::engine_glow(unit, 0, 1.0f, true, false);
    CHECK(turbo.show == render::kGlowPte && (turbo.hide & render::kGlowPe) != 0);
    // #76 t01 (BKX1_RENDER_RE 1.3 [M]): SPOILER_LOCK active - pe shown by the service, pte left shown by the toggle.
    const EngineGlow spoiler = render::engine_glow(unit, 0, 1.0f, false, false, true);
    CHECK(spoiler.show == render::kGlowPe && (spoiler.hide & (render::kGlowPe | render::kGlowPte)) == 0);
    CHECK((render::engine_glow(unit, 0, 1.0f, true, false, true).hide & render::kGlowPe) != 0);  // TURBO still hides pe
    const EngineGlow off = render::engine_glow(unit | render::kEngineGlowOff, 0, 0.0f, false, false);
    CHECK((off.hide & render::kGlowPe) != 0 && (off.show & render::kGlowPe) == 0 && off.tint < 0.0f);
    const EngineGlow timed = render::engine_glow(unit | render::kEngineGlowOff, 90, 0.0f, false, false);
    CHECK((timed.show & render::kGlowPe) != 0 && timed.tint >= 0.0f && timed.tint <= 0.2f);
    CHECK(timed.tint == render::engine_glow_flicker(90));  // a fixed value per frame left
    const EngineGlow last = render::engine_glow(unit | render::kEngineGlowOff, 1, 0.0f, false, false);
    CHECK(last.tint == 1.0f && last.tint_seconds == 0.1f);
    const EngineGlow ion = render::engine_glow(unit | render::kEngineGlowOff | render::kEngineGlowIonStun, 0, 0.0f, false, false);
    CHECK((ion.show & render::kGlowPi) != 0 && (ion.hide & render::kGlowPi) == 0 && (ion.hide & render::kGlowPe) != 0);
    const EngineGlow dying = render::engine_glow(unit, 0, 1.0f, false, true);
    CHECK((dying.hide & (render::kGlowPe | render::kGlowPte)) == (render::kGlowPe | render::kGlowPte) && (dying.show & render::kGlowPe) == 0);
    for (uint32_t f = 2; f < 400; ++f) {
        const float t = render::engine_glow_flicker(f);
        CHECK(t >= 0.0f && t <= 0.2f);
    }
    CHECK(render::engine_glow_locomotor("SIMPLE_SPACE_LOCOMOTOR") && render::engine_glow_locomotor(" simple_space_locomotor "));
    CHECK(!render::engine_glow_locomotor("FIGHTER_LOCOMOTOR") && !render::engine_glow_locomotor("STARSHIP_LOCOMOTOR") &&
          !render::engine_glow_locomotor(""));
}

void test_hardpoints() {
    {   // <HardPoint> record: known fields + every tag kept (repeats, case-insensitive lookup, empty element).
        const std::string xml =
            "<HardPoints><HardPoint Name=\"HP_Test\">\n"
            "  <Type> HARD_POINT_WEAPON_LASER </Type>\n"
            "  <Model_To_Attach>EV_Test_HP.alo</Model_To_Attach>\n"
            "  <Attachment_Bone> HP_A_BONE </Attachment_Bone>\n"
            "  <Damage_Decal />\n"
            "  <Fire_Inaccuracy_Distance> Fighter, 70.0 </Fire_Inaccuracy_Distance>\n"
            "  <Fire_Inaccuracy_Distance> Bomber, 70.0 </Fire_Inaccuracy_Distance>\n"
            "  <Damage_Particles>HP_A_EMITDAMAGE</Damage_Particles>\n"
            "  <Engine_Particles>HP_E_MAINENGINES</Engine_Particles>\n"
            "  <Engine_Death_Hide_Engine_Particles>No</Engine_Death_Hide_Engine_Particles>\n"
            "</HardPoint><HardPoint Name=\"HP_Dummy\"><Type>HARD_POINT_DUMMY_ART</Type><Is_Destroyable>No</Is_Destroyable></HardPoint></HardPoints>";
        const data::XmlDocument doc = data::XmlDocument::parse(std::vector<uint8_t>(xml.begin(), xml.end()), "hp.xml");
        CHECK(doc.ok());
        const render::HardpointDef d = render::parse_hardpoint(doc.root().child("HardPoint"));
        CHECK(d.known && d.name == "HP_Test" && d.attachment_bone == "HP_A_BONE" && d.model_to_attach == "EV_Test_HP.alo");
        CHECK(d.damage_decal.empty() && d.has_tag("damage_decal") && !d.has_tag("Health"));
        CHECK(d.tags.size() == 9 && d.tag("TYPE") == "HARD_POINT_WEAPON_LASER" && d.tag("Fire_Inaccuracy_Distance") == "Fighter, 70.0");
        CHECK(d.type == "HARD_POINT_WEAPON_LASER" && !d.dummy_art() && d.destroyable && d.damage_particles == "HP_A_EMITDAMAGE" &&
              d.engine_particles == "HP_E_MAINENGINES" && !d.hide_engine_particles);
        const render::HardpointDef dd = render::parse_hardpoint(doc.root().child("HardPoint").next_sibling("HardPoint"));
        CHECK(dd.name == "HP_Dummy" && dd.dummy_art() && !dd.destroyable && dd.hide_engine_particles);  // flag default true
    }
    // Synthetic owner (B.10 rule): Root(0) -> HP_A_BONE(1) -> {HP_A_EMITDAMAGE(2), HP_A_BLAST(3)};
    // Root -> HP_B_BONE(4) -> {HP_B_MAINENGINES(5), HP_B_EMITDAMAGE(6)}.
    assets::ModelAsset m;
    m.skeleton.names = {"Root", "HP_A_BONE", "HP_A_EMITDAMAGE", "HP_A_BLAST", "HP_B_BONE", "HP_B_MAINENGINES", "HP_B_EMITDAMAGE"};
    m.skeleton.parents = {-1, 0, 1, 1, 0, 4, 4};
    auto add = [&](const char* name, uint32_t bone, bool hidden = false) {
        assets::MeshInfo mi = mesh(name, -1, hidden);
        mi.attach_bone = bone;
        m.meshes.push_back(mi);
    };
    add("HULL", 0);              // 0
    add("HP_A_Blast", 3);        // 1 Damage_Decal of A (first match)
    add("A_SCORCH", 2, true);    // 2 ALO hidden, under A's Damage_Particles bone
    add("Shield_Stealth", 0);    // 3 state mesh
    add("ENGINE_GLOW", 5);       // 4 under B's Engine_Particles bone
    add("hp_a_blast", 0);        // 5 duplicate decal name: never reached
    add("BAD_BONE", 99);         // 6 bone out of range
    m.proxies = {{"p_a_damage", 2, false}, {"p_engine", 5, false}, {"p_b_damage", 6, false}};  // sub-objects 7, 8, 9
    const render::MeshBoneMap bm(m);
    CHECK(bm.mesh_count() == 7 && bm.bone_count() == 7 && bm.bone_of(2) == 2 && bm.bone_of(6) == -1 && bm.bone_of(100) == -1);
    CHECK(bm.parent_of(2) == 1 && bm.parent_of(0) == -1 && bm.parent_of(9) == -1);
    // Subtree: own bone or a descendant, never bone 0 (as root or as the sub-object's bone).
    CHECK(bm.in_subtree(2, 1) && bm.in_subtree(1, 1) && !bm.in_subtree(1, 0) && !bm.in_subtree(0, 0) && !bm.in_subtree(5, 1) &&
          !bm.in_subtree(-1, 1));
    CHECK(bm.meshes_on_bone(0) == (std::vector<uint32_t>{0, 3, 5}) && bm.meshes_in_subtree(1) == (std::vector<uint32_t>{1, 2}));
    CHECK(bm.meshes_in_subtree(0).empty() && bm.meshes_on_bone(-1).empty());
    std::vector<render::HardpointDef> defs(3);
    defs[0].name = "HP_A";
    defs[0].attachment_bone = "HP_A_BONE";
    defs[0].damage_decal = "HP_A_BLAST";
    defs[0].damage_particles = "hp_a_emitdamage";
    defs[0].model_to_attach = "A.alo";
    defs[1].name = "HP_B";
    defs[1].attachment_bone = "HP_B_MAINENGINES";  // attached model inside the Engine_Particles subtree
    defs[1].damage_particles = "HP_B_EMITDAMAGE";
    defs[1].engine_particles = "HP_B_MAINENGINES";
    defs[1].model_to_attach = "B.alo";
    defs[2].name = "HP_C_Dummy";
    defs[2].type = "HARD_POINT_DUMMY_ART";
    defs[2].damage_particles = "HP_A_EMITDAMAGE";  // shares A's bones
    const render::HardpointLayout l = render::build_hardpoint_layout(m, defs);
    CHECK(l.meshes == 7 && l.proxies == 3 && l.hardpoints == 3 && l.sub_objects() == 13 && l.attachment_index(1) == 11);
    CHECK(l.attach_bone == (std::vector<int32_t>{1, 5, -1}));
    CHECK(l.turret_bone == (std::vector<std::string>{"", "", ""}) && l.barrel_bone.size() == 3);
    {  // #728: Turret_Bone_Name / Barrel_Bone_Name name bones of the attached model (kept as names)
        std::vector<render::HardpointDef> td = defs;
        td[0].tags = {{"Turret_Bone_Name", "Turret_00"}, {"Barrel_Bone_Name", "Barrel_00"}};
        const render::HardpointLayout lt = render::build_hardpoint_layout(m, td);
        CHECK(lt.turret_bone[0] == "Turret_00" && lt.barrel_bone[0] == "Barrel_00" && lt.turret_bone[1].empty());
    }
    {  // #728 turret_pose: root, turret (z 1), barrel (x 1 from the turret), muzzle (x 2 from the barrel)
        assets::Skeleton sk;
        sk.names = {"Root", "Turret", "Barrel", "Muzzle"};
        sk.parents = {-1, 0, 1, 2};
        auto at = [](float x, float y, float z) {
            assets::Mat3x4 t;
            t.m[0][3] = x;
            t.m[1][3] = y;
            t.m[2][3] = z;
            return t;
        };
        sk.bind_world = {at(0, 0, 0), at(0, 0, 1), at(1, 0, 1), at(3, 0, 1)};
        std::vector<assets::Mat3x4> out;
        CHECK(!render::turret_pose(sk, {}, -1, 7, 10.0f, 20.0f, out) && out.empty());
        auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
        // yaw 90: the barrel swings from +x to +y about the turret's Z; the root and the turret's origin stay
        CHECK(render::turret_pose(sk, {}, 1, 2, 0.0f, 90.0f, out) && out.size() == 4);
        CHECK(near(out[2].m[0][3], 0.0f) && near(out[2].m[1][3], 1.0f) && near(out[2].m[2][3], 1.0f));
        CHECK(near(out[3].m[1][3], 3.0f) && near(out[1].m[2][3], 1.0f) && near(out[0].m[0][3], 0.0f));
        // pitch 90 (no yaw): the muzzle rises above the barrel (X toward +Z, the sim's fire axis)
        CHECK(render::turret_pose(sk, {}, 1, 2, 90.0f, 0.0f, out));
        CHECK(near(out[3].m[0][3], 1.0f) && near(out[3].m[2][3], 3.0f) && near(out[2].m[0][3], 1.0f));
        // #728 bone_offset_pose: the barrel (and its muzzle) moved by (0, 0, -0.5) in the barrel's frame
        assets::Mat3x4 down;
        down.m[2][3] = -0.5f;
        CHECK(!render::bone_offset_pose(sk, {}, 4, down, out));
        CHECK(render::bone_offset_pose(sk, {}, 2, down, out) && out.size() == 4);
        CHECK(near(out[2].m[2][3], 0.5f) && near(out[3].m[2][3], 0.5f) && near(out[3].m[0][3], 3.0f) && near(out[1].m[2][3], 1.0f));
        // both: yaw first, then the pitch about the turned barrel
        CHECK(render::turret_pose(sk, {}, 1, 2, 90.0f, 90.0f, out));
        CHECK(near(out[3].m[0][3], 0.0f) && near(out[3].m[1][3], 1.0f) && near(out[3].m[2][3], 3.0f));
    }
    using V = std::vector<uint8_t>;
    using U = std::vector<uint32_t>;
    //                       meshes 0..6           proxies  attachments
    CHECK(l.base == (V{0, 1, 1, 1, 0, 0, 0, 1, 0, 1, 0, 0, 0}));
    CHECK(render::build_hardpoint_layout(m, defs, true).base == (V{0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));  // ALO flags only
    CHECK(render::base_hidden_mask(m, defs) == (V{0, 1, 1, 1, 0, 0, 0}));
    CHECK(l.effects[0].show == (U{1, 2, 7}) && l.effects[0].hide.empty());
    CHECK(l.effects[1].show == (U{9}) && l.effects[1].hide == (U{4, 8, 11}));
    CHECK(l.effects[2].show.empty() && l.effects[2].hide.empty());  // DUMMY_ART: never changes visuals
    {
        std::vector<render::HardpointDef> noflag = defs;
        noflag[1].hide_engine_particles = false;
        noflag[0].destroyable = false;
        const render::HardpointLayout l2 = render::build_hardpoint_layout(m, noflag);
        CHECK(l2.effects[1].hide.empty() && l2.effects[1].show == (U{9}) && l2.effects[0].show.empty() && l2.base == l.base);
    }
    CHECK(render::meshes_named(m, "ENGINE_glow") == (U{4}) && render::meshes_named(m, "").empty());
    {   // Composition: base -> destroyed hardpoints in destruction order (show, hide) -> overrides.
        render::HardpointVisibility v;
        v.reset(3);
        CHECK(v.set_destroyed(0, true) && !v.set_destroyed(3, true) && v.destroyed(0) && v.mask().empty() && !v.ready());
        v.init(std::make_shared<const render::HardpointLayout>(l));
        const uint8_t* storage = v.mask().data();
        auto mask = [&] { return V(v.mask().begin(), v.mask().end()); };
        // A: decal + ALO-hidden scorch + proxy shown; its Model_To_Attach slot (10) erased (B.10 step (f))
        CHECK(v.ready() && mask() == (V{0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 1, 0, 0}));
        CHECK(!v.attachment_visible(0) && v.attachment_visible(1) && !v.attachment_visible(2));
        CHECK(v.set_destroyed(1, true) && v.set_destroyed(1, true) && v.destroyed_count() == 2);
        CHECK(mask() == (V{0, 0, 0, 1, 1, 0, 0, 0, 1, 0, 1, 1, 0}));  // B: damage proxy shown, engine subtree hidden
        CHECK(!v.attachment_visible(0) && !v.attachment_visible(1));
        CHECK(v.set_destroyed(2, true) && mask() == (V{0, 0, 0, 1, 1, 0, 0, 0, 1, 0, 1, 1, 0}));  // dummy: no change
        CHECK(v.set_override(3, render::MeshOverride::Show) && v.set_override(0, render::MeshOverride::Hide) &&
              !v.set_override(13, render::MeshOverride::Show));
        CHECK(v.mask()[3] == 0 && v.mask()[0] == 1);
        CHECK(v.set_override(3, render::MeshOverride::None) && v.set_override(0, render::MeshOverride::None) && v.mask()[3] == 1);
        // Debug reset (the game never repairs): back to the setup mask.
        CHECK(v.set_destroyed(0, false) && v.set_destroyed(1, false) && v.set_destroyed(2, false) && mask() == l.base);
        CHECK(v.mask().data() == storage);  // stable storage for Instance::mesh_hidden
        // Last write wins: A shows ENGINE_GLOW (4), B hides it.
        render::HardpointLayout lo = l;
        lo.effects[0].show = {4};
        render::HardpointVisibility w;
        w.reset(3);
        w.init(std::make_shared<const render::HardpointLayout>(lo));
        CHECK(w.set_destroyed(0, true) && w.set_destroyed(1, true) && w.hidden(4));
        CHECK(w.set_destroyed(0, false) && w.set_destroyed(1, false) && w.set_destroyed(1, true) && w.set_destroyed(0, true) && !w.hidden(4));
        // Fallback layout (no XML): the given mesh mask + ALO proxy flags, no effects.
        w.init(std::make_shared<const render::HardpointLayout>(render::fallback_hardpoint_layout(m, V{1, 0, 0, 0, 0, 0, 0}, 3)));
        CHECK(w.destroyed(0) && w.mask().size() == 13 && w.hidden(0) && !w.hidden(1) && !w.attachment_visible(0));
    }
    {   // r1b t03 (B.10 answer 4, 0x3a5700): a death erases the FIRST remaining sub-object named like its
        // Model_To_Attach stem - meshes, proxies, then the slots in HardPoints order; not destroyable: nothing.
        assets::ModelAsset t;
        for (const char* n : {"HULL", "mesh_twin"}) {
            assets::MeshInfo mi;
            mi.name = n;
            t.meshes.push_back(mi);
        }
        std::vector<render::HardpointDef> td(4);
        td[0].model_to_attach = "T.alo";
        td[1].model_to_attach = "t.ALO";  // the same model
        td[2].model_to_attach = "X.alo";
        td[2].destroyable = false;
        td[3].model_to_attach = "Mesh_Twin.alo";  // an owner mesh carries that name
        const render::HardpointLayout tl = render::build_hardpoint_layout(t, td);
        CHECK(tl.removes.size() == 4 && tl.removes[0] == (U{2, 3}) && tl.removes[1] == (U{2, 3}) && tl.removes[2].empty() &&
              tl.removes[3] == (U{1, 5}));
        render::HardpointVisibility tv;
        tv.reset(4);
        tv.init(std::make_shared<const render::HardpointLayout>(tl));
        CHECK(tv.set_destroyed(1, true) && !tv.attachment_visible(0) && tv.attachment_visible(1));  // the first copy goes
        CHECK(tv.set_destroyed(0, true) && !tv.attachment_visible(0) && !tv.attachment_visible(1));
        CHECK(tv.set_destroyed(3, true) && tv.hidden(1) && tv.attachment_visible(3) && tv.attachment_visible(2));
        CHECK(tv.set_destroyed(3, false) && !tv.hidden(1));  // debug reset recomputes the erasures
        CHECK(render::fallback_hardpoint_layout(t, V{0, 0}, 4).removes == std::vector<std::vector<uint32_t>>(4));
    }
    {   // Attachment transform: owner x bone (pose when given, else bind), identity bone for -1.
        assets::ModelAsset o;
        o.skeleton.names = {"Root", "B"};
        o.skeleton.parents = {-1, 0};
        o.skeleton.bind_world.resize(2);
        o.skeleton.bind_world[1].m[0][3] = 5.0f;
        Mat3x4 owner;
        owner.m[1][3] = 2.0f;
        CHECK(near_eq(render::attachment_transform(o, owner, {}, 1).m[0][3], 5.0f) && near_eq(render::attachment_transform(o, owner, {}, 1).m[1][3], 2.0f));
        std::vector<Mat3x4> pose(2);
        pose[1].m[2][3] = 7.0f;
        CHECK(near_eq(render::attachment_transform(o, owner, pose, 1).m[2][3], 7.0f) && near_eq(render::attachment_transform(o, owner, pose, 1).m[0][3], 0.0f));
        CHECK(near_eq(render::attachment_transform(o, owner, {}, -1).m[1][3], 2.0f));
    }
    render::TypeRenderInfo ti;
    ti.hardpoints = {"HP_Star_Destroyer_Weapon_FL", "HP_Star_Destroyer_Engines"};
    CHECK(ti.hardpoint_index("hp_star_destroyer_engines") == 1 && ti.hardpoint_index("HP_Nope") == -1 && ti.hardpoint_index("") == -1);
}

void* operator new(std::size_t n) {
    if (g_count_allocs.load(std::memory_order_relaxed)) {
        const uint64_t k = g_allocs.fetch_add(1, std::memory_order_relaxed);
        if (k < 8) g_alloc_sizes[k] = n;
    }
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }


int main() {
    if (alamo::test::run_synthetic_part()) {
        test_world_clip();
        test_water_lookup_rect();
        test_formats();
        test_light_semantics();
        test_hardpoints();
        test_engine_glow();
        test_layouts();
        test_samplers();
        test_camera();
        test_render_scale_extent();
        test_ssao_math();
        test_gtao_visibility();
        test_idle_spin();
        test_frame_fade();
        test_bombard_flash();
        test_lod();
        test_lighting();
        test_weather_fx();
        test_scene_color_format();
        test_pipeline_keys();
        test_ted();
        test_png();
        test_world();
        test_type_resolution();
        test_cloud_slots();
        test_scene_wind();
        test_scene_without_environment();
    }
    if (alamo::test::run_retail_part()) {
        test_scene_environment_real();
    }
    if (alamo::test::run_synthetic_part() || alamo::test::run_retail_part()) {
        std::printf("cpu: %s\n", g_fail ? "FAILED" : "ok");
    }
    if (alamo::test::run_vulkan_part() || alamo::test::run_retail_vulkan_part()) {
        const int gpu = run_gpu(ALAMO_RENDER_SOURCE_DIR);
        if (gpu) ++g_fail;
    }
    std::printf("%s (%d failures)\n", g_fail ? "FAILED" : "PASSED", g_fail);
    return g_fail ? 1 : 0;
}
