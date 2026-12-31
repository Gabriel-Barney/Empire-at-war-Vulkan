// R5 t04 tests: ability beams (legacy docs/re/ABILITY_VISUALS.md 2, 4, 6 finding 1). CPU: GameConstants / style / lightning
// parsing, ribbon + dot + lightning geometry, per-beam animation (scroll, dot travel, one-shots, super-laser continuation),
// SnapshotBeam -> world endpoints (bones, hardpoint, Ranged_Target_Z_Adjust, zap nearest bone), snapshot digest /
// interpolation, apply_beams on a real AbilitySystem + CombatSystem (tractor, energy weapon, laser-defense zap). GPU (needs
// ALAMO_FOC_DATA, Vulkan 1.3): the beams drawn additive by Renderer::set_beams in the Transparent bucket, validation 0
// errors.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "alamo/assets/asset_cache.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/objects/ability_element.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/render/beams.hpp"
#include "alamo/render/map_scene.hpp"
#include "alamo/render/pipelines.hpp"
#include "alamo/render/png.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/render/sim_beams.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/render/waypoint_lines.hpp"
#include "alamo/rhi/rhi.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/vfs/vfs.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/render/test/gpu.hpp"
#include "renderer_core.hpp"  // RendererCore inspection points (src/, target alamo_render_internal)

using namespace alamo;

using ::alamo::test::g_fail;
#define CHECK_NEAR(a, b, eps)                                                                                          \
    do {                                                                                                               \
        const double va_ = static_cast<double>(a), vb_ = static_cast<double>(b);                                       \
        if (!(std::fabs(va_ - vb_) <= (eps))) {                                                                        \
            std::printf("FAIL %s:%d: %s ~ %s (%.6g vs %.6g)\n", __FILE__, __LINE__, #a, #b, va_, vb_);                \
            ++g_fail;                                                                                                  \
        }                                                                                                              \
    } while (0)

using ::alamo::test::env_or_empty;

using render::Float3;
static std::span<const uint8_t> bytes_of(const std::string& s) {
    return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}
static float len3(const Float3& a, const Float3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

// ------------------------------------------------------------------------------------------------ #319 waypoint lines
static void test_waypoint_lines() {
    using Dash = std::pair<float, float>;
    // 0x428db0: dashes from the segment start, pattern coordinate (s + phase) mod (dash + gap) < dash
    CHECK((render::waypoint_segment_dashes(20.0f, 5.0f, 5.0f, 0.0f) == std::vector<Dash>{{0.0f, 5.0f}, {10.0f, 15.0f}}));
    CHECK((render::waypoint_segment_dashes(20.0f, 5.0f, 5.0f, 3.0f) == std::vector<Dash>{{0.0f, 2.0f}, {7.0f, 12.0f}, {17.0f, 20.0f}}));
    CHECK((render::waypoint_segment_dashes(20.0f, 5.0f, 5.0f, 7.0f) == std::vector<Dash>{{3.0f, 8.0f}, {13.0f, 18.0f}}));  // phase in the gap
    CHECK(render::waypoint_segment_dashes(20.0f, 5.0f, 5.0f, -1.0f) == render::waypoint_segment_dashes(20.0f, 5.0f, 5.0f, 0.0f));
    CHECK(render::waypoint_segment_dashes(20.0f, 5.0f, 5.0f, 10.0f) == render::waypoint_segment_dashes(20.0f, 5.0f, 5.0f, 0.0f));
    CHECK(render::waypoint_segment_dashes(20.0f, 5.0f, 5.0f, 12.0f) == render::waypoint_segment_dashes(20.0f, 5.0f, 5.0f, 0.0f));
    CHECK(render::waypoint_segment_dashes(20.0f, 0.0f, 5.0f, 0.0f).empty() && render::waypoint_segment_dashes(0.0f, 5.0f, 5.0f, 0.0f).empty());
    CHECK(render::waypoint_segment_dashes(1e6f, 0.001f, 0.001f, 0.0f).size() == render::kMaxWaypointLineDashes);
    // 0x3e240: segments from the last point back to the first, the phase carried by the segment lengths
    render::WaypointLine l;
    l.points = {{0, 0, 0}, {10, 0, 0}, {10, 20, 0}};
    std::vector<std::pair<Float3, Float3>> ps;
    render::waypoint_line_pieces(l, ps);  // solid: one piece per segment, the later point first
    CHECK(ps.size() == 2 && ps[0].first.y == 20.0f && ps[0].second.y == 0.0f && ps[1].first.x == 10.0f && ps[1].second.x == 0.0f);
    l.dash = 5.0f;
    l.gap = 5.0f;
    ps.clear();
    render::waypoint_line_pieces(l, ps);  // C->B (20 long): 0-5, 10-15; phase 20 wraps to 0; B->A (10): 0-5
    CHECK(ps.size() == 3);
    if (ps.size() == 3) {
        CHECK(ps[0].first.y == 20.0f && ps[0].second.y == 15.0f && ps[1].first.y == 10.0f && ps[1].second.y == 5.0f);
        CHECK(ps[2].first.x == 10.0f && ps[2].second.x == 5.0f && ps[2].first.y == 0.0f);
    }
    l.phase = 3.0f;  // C->B: 0-2, 7-12, 17-20; phase 23 -> 3; B->A: 0-2, 7-10
    ps.clear();
    render::waypoint_line_pieces(l, ps);
    CHECK(ps.size() == 5 && len3(ps[0].first, ps[0].second) == 2.0f && ps[4].second.x == 0.0f);
    {  // #1247 0x3e240: the WaypointFlagModelName model at every point after the unit's, last first, `drop` below the line
        // ledger: verifies GameConstants.WaypointFlagModelName
        render::WaypointLine fl;
        fl.points = {{0, 0, 1}, {10, 0, 3}, {10, 20, 5}};
        std::vector<render::Mat3x4> flags;
        render::waypoint_flag_transforms(fl, 1.0f, flags);
        CHECK(flags.size() == 2 && flags[0].m[1][3] == 20.0f && flags[0].m[2][3] == 4.0f && flags[1].m[0][3] == 10.0f &&
              flags[1].m[1][3] == 0.0f && flags[1].m[2][3] == 2.0f && flags[0].m[0][0] == 1.0f && flags[0].m[0][1] == 0.0f);
        fl.points.resize(1);
        render::waypoint_flag_transforms(fl, 0.0f, flags);
        CHECK(flags.size() == 2);  // one point: nothing more
    }
    // geometry: camera-facing quads one pixel wide on the screen, colour (255, 128, 128, 128) as a D3D colour, UV 0
    render::OrbitCamera cam;
    cam.target = {0, 0, 0};
    cam.pitch = 1.2f;
    cam.distance = 500.0f;
    const render::ViewMatrices v = render::make_view(cam, 1280, 720, 10.0f, 7000.0f);
    render::WaypointLine w;
    w.points = {{-100, 0, 0}, {100, 30, 0}};
    render::WaypointLineGeometry geo;
    geo.build(std::span<const render::WaypointLine>(&w, 1), v);
    CHECK(geo.lines == 1 && geo.pieces == 1 && geo.vertices.size() == 4 && geo.indices.size() == 6);
    CHECK(!geo.vertices.empty() && geo.vertices[0].color == 0x80FF8080u && geo.vertices[0].uv[0] == 0.0f && geo.vertices[0].uv[1] == 0.0f);
    auto to_px = [&](const render::PrimVertex& p, float& x, float& y) {
        const render::Float4 c = v.view_proj * render::Float4{p.pos[0], p.pos[1], p.pos[2], 1.0f};
        x = (c.x / c.w + 1.0f) * 0.5f * 1280.0f;
        y = (1.0f - c.y / c.w) * 0.5f * 720.0f;
    };
    for (size_t e = 0; e + 1 < geo.vertices.size(); e += 2) {
        float ax = 0, ay = 0, bx = 0, by = 0;
        to_px(geo.vertices[e], ax, ay);
        to_px(geo.vertices[e + 1], bx, by);
        const float wpx = std::sqrt((ax - bx) * (ax - bx) + (ay - by) * (ay - by));
        CHECK(wpx > 0.85f && wpx <= 1.01f);  // 1 px across (less when the piece is seen at a slant)
        std::printf("waypoint line: end %zu is %.3f px wide\n", e / 2, wpx);
    }
    geo.build({}, v);
    CHECK(geo.vertices.empty() && geo.lines == 0);
}

// ------------------------------------------------------------------------------------------------ data
static void test_constants_and_styles() {
    render::BeamConstants gc;  // vanilla defaults
    CHECK(gc.tractor.width == 10.0f && gc.tractor.frames == 10 && gc.tractor.color[1] == 75 && gc.tractor.color[0] == 0);
    CHECK(gc.energy.width == 30.0f && gc.energy.color[0] == 255 && gc.energy.color[1] == 75 && gc.energy.texture == "tractor_beam00.tga");
    const std::string xml =
        "<GameConstants><Tractor_Beam_Width>12.5</Tractor_Beam_Width><Tractor_Beam_Frames>8</Tractor_Beam_Frames>"
        "<Tractor_Beam_Texture>tb.tga</Tractor_Beam_Texture><Tractor_Beam_Color>1, 2, 3</Tractor_Beam_Color>"
        "<Energy_Beam_Width>31</Energy_Beam_Width><Energy_Beam_Color>9, 8, 7, 6</Energy_Beam_Color></GameConstants>";
    render::BeamConstants g2;
    CHECK(render::parse_beam_constants(bytes_of(xml), g2));
    CHECK(g2.tractor.width == 12.5f && g2.tractor.frames == 8 && g2.tractor.texture == "tb.tga" && g2.tractor.color[2] == 3 &&
          g2.tractor.color[3] == 255);
    CHECK(g2.energy.width == 31.0f && g2.energy.color[0] == 9 && g2.energy.color[3] == 6 && g2.energy.frames == 10);
    const std::string bad = "<GameConstants><unclosed>";
    render::BeamConstants g3;
    CHECK(!render::parse_beam_constants(bytes_of(bad), g3) || g3.tractor.width == 10.0f);

    // GC-only styles (4.2 fallbacks, 2, 4.3, 4.4)
    const render::BeamStyle tr = render::default_beam_style(render::kBeamTractor, gc);
    CHECK(tr.mode == 0 && tr.dots == 4 && tr.dot_dir == -1 && tr.lightning == "Tractor_Beam" && tr.start_bone == "HP_trac_bone" &&
          tr.width == 10.0f && tr.color[1] == 75);
    const render::BeamStyle ew = render::default_beam_style(render::kBeamEnergyWeapon, gc);
    CHECK(ew.mode == 0 && ew.dots == 10 && ew.dot_dir == 1 && ew.lightning == "Piet_Energy_Weapon" && ew.width == 30.0f && ew.color[0] == 255);
    const render::BeamStyle sl = render::default_beam_style(render::kBeamSuperLaser, gc);
    CHECK(sl.mode == 1 && sl.dots == 0 && sl.lightning.empty() && sl.texture == "tractor_beam01.tga" && sl.frames == 5 &&
          sl.color[1] == 237);
    const render::BeamStyle zp = render::default_beam_style(render::kBeamLaserZap, gc);
    CHECK(zp.mode == 0 && zp.dots == 0 && zp.lifetime == 2 && zp.width == 4.0f && zp.color[2] == 235);

    // LightningEffectTypes
    const render::LightningLibrary lib = render::LightningLibrary::builtin();
    const render::LightningStyle* tb = lib.find("tractor_beam");
    CHECK(tb && tb->helix() && tb->radius == 5.0f && tb->rotations_per_second == 3.0f && tb->bolts == 3 && tb->update_all &&
          tb->color_start[0] == 255 && tb->color_start[1] == 255 && tb->color_start[2] == 0);
    const render::LightningStyle* pw = lib.find("Piet_Energy_Weapon");
    CHECK(pw && !pw->helix() && pw->bolts == 5 && pw->detail == 2.0f && pw->width_max == 3.0f && pw->width_min == 0.3f &&
          pw->color_start[1] == 75 && pw->color_end[1] == 255);
    render::LightningLibrary lib2;
    const std::string lx =
        "<LightningEffects><LightningEffect name=\"Leech_Shields\"><Width_Max>2</Width_Max><Width_Min>.5</Width_Min>"
        "<Displace>0.3, 0.3, 0.0</Displace><Detail>.5</Detail><Color_Start>34,34,235,255</Color_Start>"
        "<Color_End>0,0,0,0</Color_End><Number_Bolts>4</Number_Bolts><Update_All>true</Update_All></LightningEffect></LightningEffects>";
    CHECK(lib2.load(bytes_of(lx)) && lib2.size() == 1);
    const render::LightningStyle* ls = lib2.find("LEECH_SHIELDS");
    CHECK(ls && ls->bolts == 4 && ls->width_min == 0.5f && ls->displace[0] == 0.3f && ls->color_start[2] == 235 && ls->update_all);
    if (!ls) return;
    CHECK(ls->texture_repeat == 0.0f && ls->texture_scroll == 0.0f);  // #732: absent -> stretched, still
    // ledger: verifies LightningEffect.Texture_Repeat
    // ledger: verifies LightningEffect.Texture_Scroll
    const std::string kx = "<LightningEffects><LightningEffect name=\"Kessel_Mouse_Droid_Hack\"><Texture_Repeat>1</Texture_Repeat>"
                           "<Texture_Scroll>50</Texture_Scroll></LightningEffect></LightningEffects>";
    CHECK(lib2.load(bytes_of(kx)) && lib2.size() == 2);
    const render::LightningStyle* kl = lib2.find("Kessel_Mouse_Droid_Hack");
    CHECK(kl && kl->texture_repeat == 1.0f && kl->texture_scroll == 50.0f);  // FoC's only non-zero record
}

// ------------------------------------------------------------------------------------------------ geometry
static render::BeamInstance make_beam(uint8_t kind, Float3 a, Float3 b, const render::BeamConstants& gc = {}) {
    render::BeamInstance bi;
    bi.key = kind;
    bi.kind = kind;
    bi.start = a;
    bi.end = b;
    bi.style = render::default_beam_style(kind, gc);
    return bi;
}

static void test_geometry() {
    CHECK_NEAR(render::van_der_corput(1), 0.5, 1e-7);
    CHECK_NEAR(render::van_der_corput(2), 0.25, 1e-7);
    CHECK_NEAR(render::van_der_corput(3), 0.75, 1e-7);
    CHECK_NEAR(render::van_der_corput(4), 0.125, 1e-7);
    CHECK_NEAR(render::van_der_corput(10), 0.3125, 1e-7);

    Float3 dir, side;
    float len = 0;
    CHECK(render::beam_frame({0, 0, 0}, {100, 0, 0}, dir, len, side) && len == 100.0f && dir.x == 1.0f);
    CHECK(side.z == 0.0f && std::fabs(side.x * dir.x + side.y * dir.y) < 1e-6f && std::fabs(side.y) == 1.0f);  // horizontal width axis
    CHECK(render::beam_frame({0, 0, 0}, {0, 0, 50}, dir, len, side) && side.x == 1.0f && side.y == 0.0f);  // vertical: fallback +X
    CHECK(!render::beam_frame({1, 2, 3}, {1, 2, 3}, dir, len, side));

    // mode 0: one quad, +-W/2 across, U 1 -> 0 across, V 1 (start) -> 0 (end)
    render::BeamInstance t = make_beam(render::kBeamTractor, {0, 0, 0}, {300, 0, 0});
    std::vector<render::PrimVertex> v;
    std::vector<uint32_t> idx;
    CHECK(render::beam_ribbon(t, 0.0f, v, idx) && v.size() == 4 && idx.size() == 6);
    CHECK_NEAR(len3({v[0].pos[0], v[0].pos[1], v[0].pos[2]}, {v[1].pos[0], v[1].pos[1], v[1].pos[2]}), 10.0, 1e-4);  // W across
    CHECK_NEAR(len3({v[0].pos[0], v[0].pos[1], v[0].pos[2]}, {v[2].pos[0], v[2].pos[1], v[2].pos[2]}), 300.0, 1e-3);  // L along
    CHECK(v[0].uv[0] == 1.0f && v[1].uv[0] == 0.0f && v[0].uv[1] == 1.0f && v[2].uv[1] == 0.0f);
    CHECK(v[0].color == (uint32_t{75} << 8 | 0xFF000000u));  // beam colour (0, 75, 0, 255) as D3DCOLOR
    // mode 1: segments of 200 W, U 0 -> 200 along; the partial last segment has U = remainder / W; the scroll subtracts
    render::BeamInstance s = make_beam(render::kBeamTractor, {0, 0, 0}, {5000, 0, 0});
    s.style.mode = 1;
    v.clear();
    idx.clear();
    CHECK(render::beam_ribbon(s, 0.0f, v, idx) && v.size() == 12 && idx.size() == 18);  // W 10: 2000 + 2000 + 1000
    CHECK(v[0].uv[0] == 0.0f && v[2].uv[0] == 200.0f && v[4].uv[0] == 0.0f && v[6].uv[0] == 200.0f && v[10].uv[0] == 100.0f);
    CHECK(v[0].uv[1] == 1.0f && v[1].uv[1] == 0.0f);  // V 1 -> 0 across
    CHECK_NEAR(v[2].pos[0], 2000.0, 1e-3);
    v.clear();
    idx.clear();
    CHECK(render::beam_ribbon(s, 0.25f, v, idx) && v[0].uv[0] == -0.25f && v[2].uv[0] == 199.75f);
    // dot: 3.5 x 3.5 in the ribbon plane, colour 0.7 x beam colour
    v.clear();
    idx.clear();
    CHECK(render::beam_dot(t, 0.5f, v, idx) && v.size() == 4);
    CHECK_NEAR(len3({v[0].pos[0], v[0].pos[1], v[0].pos[2]}, {v[1].pos[0], v[1].pos[1], v[1].pos[2]}), 3.5, 1e-4);
    CHECK_NEAR(v[0].pos[0] + v[3].pos[0], 300.0, 1e-3);  // centred on 0.5 along the beam
    CHECK(((v[0].color >> 8) & 0xFF) == 53 && ((v[0].color >> 24) & 0xFF) == 179);  // 75 x 0.7 = 52.5, 255 x 0.7 = 178.5

    // lightning: helix at radius 5 around the axis, endpoints on/near it, deterministic; arc: exact endpoints, 2^(detail+3)
    const render::LightningLibrary lib = render::LightningLibrary::builtin();
    const render::LightningStyle& helix = *lib.find("Tractor_Beam");
    const std::vector<Float3> hp = render::lightning_points(helix, {0, 0, 0}, {400, 0, 0}, 77u, 0.5f, 0.0f);
    CHECK(hp.size() >= 5);
    for (size_t i = 1; i + 1 < hp.size(); ++i) {
        const float r = std::sqrt(hp[i].y * hp[i].y + hp[i].z * hp[i].z);
        CHECK(r > 3.5f && r < 6.5f);  // radius 5 + a small shimmer
    }
    CHECK(render::lightning_points(helix, {0, 0, 0}, {400, 0, 0}, 77u, 0.5f, 0.0f).size() == hp.size() &&
          render::lightning_points(helix, {0, 0, 0}, {400, 0, 0}, 77u, 0.5f, 0.0f)[3].y == hp[3].y);
    CHECK(render::lightning_points(helix, {0, 0, 0}, {400, 0, 0}, 77u, 0.5f, 0.0f)[3].y !=
          render::lightning_points(helix, {0, 0, 0}, {400, 0, 0}, 77u, 0.6f, 0.0f)[3].y);  // rotates with time
    const std::vector<Float3> arc = render::lightning_points(*lib.find("Piet_Energy_Weapon"), {0, 0, 0}, {800, 0, 0}, 5u, 0.0f, 0.0f);
    CHECK(arc.size() == 33 && arc.front().x == 0.0f && arc.back().x == 800.0f);  // Detail 2 -> 5 levels -> 32 segments
    float maxoff = 0.0f;
    for (const Float3& p : arc) maxoff = std::max(maxoff, std::sqrt(p.y * p.y + p.z * p.z));
    CHECK(maxoff > 1.0f && maxoff < 200.0f);  // jagged, not a straight line
    const std::vector<Float3> arc2 = render::lightning_points(*lib.find("Piet_Energy_Weapon"), {0, 0, 0}, {800, 0, 0}, 6u, 0.0f, 0.0f);
    CHECK(arc2.size() == arc.size() && arc2[7].y != arc[7].y);  // a different seed, a different bolt
    std::vector<render::PrimVertex> sv;
    std::vector<uint32_t> si;
    const uint8_t col[4] = {255, 75, 0, 0};
    render::lightning_strip(arc, {400, -500, 300}, 1.5f, col, sv, si);
    CHECK(sv.size() == 66 && si.size() == 32 * 6 && sv[0].uv[1] == 0.0f && sv[64].uv[1] == 1.0f);
    CHECK_NEAR(len3({sv[10].pos[0], sv[10].pos[1], sv[10].pos[2]}, {sv[11].pos[0], sv[11].pos[1], sv[11].pos[2]}), 1.5, 1e-3);
    // #732 Texture_Repeat / Texture_Scroll (0x7b3bf0 / 0x7b3740): V along the bolt runs to arc length / repeat, then shifts by
    // frac(scroll x age).
    const std::vector<Float3> straight = {{0, 0, 0}, {50, 0, 0}, {100, 0, 0}};
    sv.clear();
    si.clear();
    render::lightning_strip(straight, {50, -500, 0}, 1.0f, col, sv, si, 25.0f, 0.25f);
    CHECK(sv.size() == 6 && sv[0].uv[1] == 0.25f && sv[2].uv[1] == 2.25f && sv[4].uv[1] == 4.25f);  // 100 / 25 = 4 repeats
    CHECK(render::lightning_scroll_offset(0.0f, 3.7f) == 0.0f);
    CHECK_NEAR(render::lightning_scroll_offset(50.0f, 0.105f), 0.25, 1e-4);  // 5.25 -> 0.25
    CHECK_NEAR(render::lightning_scroll_offset(-1.0f, 0.25f), 0.75, 1e-6);   // frac of -0.25
}

// ------------------------------------------------------------------------------------------------ animation
static void test_animation() {
    const render::LightningLibrary lib = render::LightningLibrary::builtin();
    // tractor: dots start at 0.45 0.70 0.50 0.89 from the owner end and travel towards the owner, 1/50 per tick
    {
        render::BeamAnimator an;
        an.set_lightning(&lib);
        const render::BeamInstance t = make_beam(render::kBeamTractor, {0, 0, 0}, {500, 0, 0});
        an.step(100, std::span<const render::BeamInstance>(&t, 1));
        CHECK(an.draws().size() == 1 && an.draws()[0].dots.size() == 4);
        CHECK_NEAR(an.draws()[0].dots[0], 0.45, 1e-6);
        CHECK_NEAR(an.draws()[0].dots[3], 0.89, 1e-6);
        an.step(100, std::span<const render::BeamInstance>(&t, 1));  // same tick: nothing advances
        CHECK_NEAR(an.draws()[0].dots[0], 0.45, 1e-6);
        an.step(101, std::span<const render::BeamInstance>(&t, 1));
        CHECK_NEAR(an.draws()[0].dots[0], 0.43, 1e-5);
        CHECK_NEAR(an.draws()[0].dots[1], 0.68, 1e-5);
        an.step(104, std::span<const render::BeamInstance>(&t, 1));  // 3 ticks at once
        CHECK_NEAR(an.draws()[0].dots[0], 0.37, 1e-5);
        for (uint64_t k = 105; k <= 154; ++k) an.step(k, std::span<const render::BeamInstance>(&t, 1));  // 50 more: a full loop
        CHECK_NEAR(an.draws()[0].dots[0], 0.37, 1e-4);
        // wraps into [0, 1)
        render::BeamAnimator w;
        render::BeamInstance t2 = t;
        t2.style.dots = 1;
        w.step(0, std::span<const render::BeamInstance>(&t2, 1));
        for (uint64_t k = 1; k <= 23; ++k) w.step(k, std::span<const render::BeamInstance>(&t2, 1));
        CHECK(w.draws()[0].dots[0] >= 0.0f && w.draws()[0].dots[0] < 1.0f);  // 0.45 - 23/50 = -0.01 -> 0.99
        CHECK_NEAR(w.draws()[0].dots[0], 0.99, 1e-4);
    }
    // energy weapon: 10 dots from the van der Corput sequence, travelling owner -> target
    {
        render::BeamAnimator an;
        const render::BeamInstance e = make_beam(render::kBeamEnergyWeapon, {0, 0, 0}, {500, 0, 0});
        an.step(0, std::span<const render::BeamInstance>(&e, 1));
        CHECK(an.draws()[0].dots.size() == 10 && an.draws()[0].dots[0] == 0.5f && an.draws()[0].dots[1] == 0.25f);
        an.step(1, std::span<const render::BeamInstance>(&e, 1));
        CHECK_NEAR(an.draws()[0].dots[0], 0.52, 1e-5);
    }
    // super laser: the texture scrolls one repeat every `frames` ticks
    {
        render::BeamAnimator an;
        render::BeamInstance sl = make_beam(render::kBeamSuperLaser, {0, 0, 0}, {1000, 0, 0});
        an.step(0, std::span<const render::BeamInstance>(&sl, 1));
        CHECK(an.draws()[0].u_offset == 0.0f && an.draws()[0].dots.empty() && an.draws()[0].lightning == nullptr);
        an.step(1, std::span<const render::BeamInstance>(&sl, 1));
        CHECK_NEAR(an.draws()[0].u_offset, 0.2, 1e-6);
        an.step(5, std::span<const render::BeamInstance>(&sl, 1));  // 4 more ticks
        CHECK_NEAR(an.draws()[0].u_offset, 0.0, 1e-6);  // wrapped after 5 ticks in all
        // continuation (4.3): the beam disappears -> kept for `continuation` ticks, ending at start + 2 x (end - start)
        sl.style.continuation = 2;
        an.step(6, std::span<const render::BeamInstance>(&sl, 1));
        an.step(7, {});
        CHECK(an.draws().size() == 1 && an.draws()[0].beam.end.x == 2000.0f && an.draws()[0].beam.start.x == 0.0f);
        an.step(8, {});
        CHECK(an.draws().size() == 1);
        an.step(9, {});
        CHECK(an.draws().empty());
        // a plain beam that vanishes is gone at once
        render::BeamInstance tt = make_beam(render::kBeamTractor, {0, 0, 0}, {10, 0, 0});
        an.step(10, std::span<const render::BeamInstance>(&tt, 1));
        an.step(11, {});
        CHECK(an.draws().empty());
    }
    // zap: a one-shot lives `lifetime` (= Laser_Beam_Frames 2) ticks on its own, a repeat of the key does not extend it
    {
        render::BeamAnimator an;
        render::BeamInstance z = make_beam(render::kBeamLaserZap, {0, 0, 0}, {0, 100, 0});
        z.continuous = false;
        z.key = 777;
        an.step(10, std::span<const render::BeamInstance>(&z, 1));
        CHECK(an.draws().size() == 1);
        an.step(11, std::span<const render::BeamInstance>(&z, 1));
        CHECK(an.draws().size() == 1);
        an.step(12, {});
        CHECK(an.draws().empty());
    }
    // lightning: the Tractor_Beam effect has up to 3 bolts, Piet_Energy_Weapon up to 5; same seed -> same bolts
    {
        render::BeamAnimator a1(42u), a2(42u);
        a1.set_lightning(&lib);
        a2.set_lightning(&lib);
        const render::BeamInstance t = make_beam(render::kBeamTractor, {0, 0, 0}, {500, 0, 0});
        const render::BeamInstance e = make_beam(render::kBeamEnergyWeapon, {0, 100, 0}, {500, 100, 0});
        render::BeamInstance both[2] = {t, e};
        both[1].key = 99;
        size_t max_t = 0, max_e = 0;
        for (uint64_t k = 0; k < 40; ++k) {
            a1.step(k, both);
            a2.step(k, both);
            max_t = std::max(max_t, a1.draws()[0].bolts.size());
            max_e = std::max(max_e, a1.draws()[1].bolts.size());
            CHECK(a1.draws()[0].bolts.size() == a2.draws()[0].bolts.size() && a1.draws()[1].bolts.size() == a2.draws()[1].bolts.size());
            if (!a1.draws()[0].bolts.empty()) CHECK(a1.draws()[0].bolts[0].seed == a2.draws()[0].bolts[0].seed);
        }
        CHECK(max_t == 3 && max_e >= 1 && max_e <= 5);
        CHECK(a1.draws()[0].lightning && a1.draws()[0].lightning->helix() && a1.draws()[1].lightning && !a1.draws()[1].lightning->helix());
        // Update_All: the shape seed of a live tractor bolt changes every tick
        const uint32_t s0 = a1.draws()[0].bolts.empty() ? 0u : a1.draws()[0].bolts[0].seed;
        a1.step(40, both);
        a1.step(41, both);
        CHECK(!a1.draws()[0].bolts.empty() && a1.draws()[0].bolts[0].seed != s0);
        a1.set_lightning(nullptr);  // resets
        CHECK(a1.draws().empty() || a1.size() == 0);
    }
}

static void test_geometry_build() {
    const render::LightningLibrary lib = render::LightningLibrary::builtin();
    render::BeamAnimator an(1u);
    an.set_lightning(&lib);
    render::BeamInstance in[3] = {make_beam(render::kBeamTractor, {0, 0, 0}, {500, 0, 0}),
                                  make_beam(render::kBeamEnergyWeapon, {0, 200, 0}, {500, 200, 0}),
                                  make_beam(render::kBeamSuperLaser, {0, -200, 0}, {500, -200, 0})};
    in[1].key = 2;
    in[2].key = 3;
    for (uint64_t k = 0; k < 20; ++k) an.step(k, in);
    render::OrbitCamera cam;
    cam.distance = 900.0f;
    const render::ViewMatrices view = render::make_view(cam, 640, 360, 10.0f, 7000.0f);
    render::BeamGeometry geo;
    geo.build(an.draws(), view);
    CHECK(geo.ribbons == 3 && geo.skipped == 0 && geo.dots == 14 && geo.bolts >= 4);
    // batches per texture: tractor_beam00 (tractor + energy ribbons), tractor_beam01 (super laser), the dot texture, the bolts
    bool b00 = false, b01 = false, dot = false, lit = false;
    uint32_t total = 0;
    for (const render::BeamGeometry::Batch& b : geo.batches) {
        b00 = b00 || (b.texture == "tractor_beam00.tga" && b.index_count == 12);
        b01 = b01 || (b.texture == "tractor_beam01.tga" && b.index_count == 6 * 1);
        dot = dot || (b.texture == render::kBeamDotTexture && b.index_count == 14 * 6);
        lit = lit || (b.texture == render::kBeamLightningTexture && b.index_count > 0);
        total += b.index_count;
        CHECK(b.first_index + b.index_count <= geo.indices.size());
    }
    CHECK(b00 && dot && lit);
    CHECK(b01 || geo.batches.size() >= 3);  // 1000 W 35 mode 1 is one 7000-long segment
    CHECK(total == geo.indices.size());
    for (uint32_t i : geo.indices) CHECK(i < geo.vertices.size());
    // a degenerate beam is skipped
    render::BeamInstance d = make_beam(render::kBeamTractor, {1, 1, 1}, {1, 1, 1});
    render::BeamAnimator an2;
    an2.step(0, std::span<const render::BeamInstance>(&d, 1));
    render::BeamGeometry g2;
    g2.build(an2.draws(), view);
    CHECK(g2.ribbons == 0 && g2.skipped == 1 && g2.vertices.empty());
}

// ------------------------------------------------------------------------------------------------ snapshot -> world beams
static render::SnapshotObject obj(objects::ObjectId id, objects::TypeIndex type, float x, float y, float z, int32_t owner) {
    render::SnapshotObject o;
    o.id = id;
    o.type = type;
    o.owner = owner;
    o.position = {x, y, z};
    return o;
}

static void test_frame_resolution() {
    render::BeamStyleTable styles;
    styles.set_z_adjust(1, 12.0f);
    styles.set_hardpoint_bones(1, {"HP_Turbolaser_01", "HP_Shield_Gen"});
    render::InterpolatedFrame f;
    f.objects = {obj(10, 0, 0, 0, 0, 0), obj(20, 1, 600, 0, 0, 1), obj(30, 1, 600, 500, 0, 1)};
    // bone source: owner HP_trac_bone at (5, 0, 7), MuzzleA_00 at (9, 0, 0), muzzleB_00 / muzzleB_01; target hardpoint bone at (610, 3, 4)
    const render::BeamBoneFn bone = [](const render::SnapshotObject& o, std::string_view name, Vec3& out) {
        if (o.id == 10 && name == "HP_trac_bone") out = {5, 0, 7};
        else if (o.id == 10 && name == "MuzzleA_00") out = {9, 0, 0};
        else if (o.id == 10 && name == "muzzleB_00") out = {0, 50, 0};
        else if (o.id == 10 && name == "muzzleB_01") out = {0, -50, 0};
        else if (o.id == 20 && name == "HP_Shield_Gen") out = {610, 3, 4};
        else return false;
        return true;
    };
    render::SnapshotBeam tr;
    tr.kind = render::kBeamTractor;
    tr.owner = 10;
    tr.target = 20;
    tr.end_z_adjust = 12.0f;
    tr.style = render::default_beam_style(render::kBeamTractor, {});
    render::SnapshotBeam ew;
    ew.kind = render::kBeamEnergyWeapon;
    ew.owner = 10;
    ew.target = 20;
    ew.hardpoint = 1;
    ew.end_z_adjust = 12.0f;
    ew.style = render::default_beam_style(render::kBeamEnergyWeapon, {});
    render::SnapshotBeam sl;
    sl.kind = render::kBeamSuperLaser;
    sl.owner = 10;
    sl.target = 30;
    sl.style = render::default_beam_style(render::kBeamSuperLaser, {});
    render::SnapshotBeam zp;
    zp.kind = render::kBeamLaserZap;
    zp.owner = 10;
    zp.fixed_end = true;
    zp.end = {0, 80, 0};
    zp.frame = 1234;
    zp.style = render::default_beam_style(render::kBeamLaserZap, {});
    zp.style.bones = {"muzzleB_00", "muzzleB_01", "nope"};
    auto captured = std::make_shared<render::SimSnapshot>();
    f.held = captured;
    captured->beams = {tr, ew, sl, zp};
    const std::vector<render::BeamInstance> out = render::beams_from_frame(f, &styles, bone);
    CHECK(out.size() == 4);
    if (out.size() == 4) {
        CHECK(out[0].kind == 30 && out[0].start.x == 5.0f && out[0].start.z == 7.0f && out[0].end.x == 600.0f && out[0].end.z == 12.0f);
        CHECK(out[0].continuous);
        CHECK(out[1].kind == 31 && out[1].end.x == 610.0f && out[1].end.y == 3.0f && out[1].end.z == 4.0f);  // the hardpoint's bone
        CHECK(out[2].kind == 55 && out[2].start.x == 9.0f && out[2].end.y == 500.0f);  // MuzzleA_00, target centre (type 1 has z adjust only via the record: 0)
        CHECK(out[3].kind == 56 && !out[3].continuous && out[3].start.y == 50.0f && out[3].end.y == 80.0f);  // nearest bone to the end point
        CHECK(out[0].key != out[1].key && out[3].key != beam_key(captured->beams[0]));
    }
    // no bone source: owner position, target centre + z
    const std::vector<render::BeamInstance> nb = render::beams_from_frame(f, &styles, {});
    CHECK(nb.size() == 4 && nb[0].start.x == 0.0f && nb[1].end.x == 600.0f && nb[1].end.z == 12.0f);
    // hidden / missing endpoints are left out
    f.objects[1].flags = render::kSnapFogHidden;  // the tractor / energy target
    CHECK(render::beams_from_frame(f, &styles, bone).size() == 2);
    f.objects[0].flags = render::kSnapContained;  // the owner
    CHECK(render::beams_from_frame(f, &styles, bone).empty());
    f.objects.erase(f.objects.begin() + 2);
    f.objects[0].flags = 0;
    CHECK(render::beams_from_frame(f, &styles, bone).size() == 1);  // only the zap (fixed end) remains
}

// vis1 t08 (ABILITY_PARTICLES §5): Drain_Life bolts - one record per victim (own key), the far end at Drain_Target_Bone_Name
// when the victim's model has it (else centre + z adjust), and a style without a texture draws its lightning only.
static void test_drain_beams() {
    render::InterpolatedFrame f;
    f.objects = {obj(10, 0, 0, 0, 0, 0), obj(20, 1, 600, 0, 0, 1), obj(30, 1, 600, 500, 0, 1)};
    const render::BeamBoneFn bone = [](const render::SnapshotObject& o, std::string_view name, Vec3& out) {
        if (o.id == 10 && name == "HP_Drain") out = {4, 0, 20};
        else if (o.id == 20 && name == "B_Chest") out = {601, 0, 9};
        else return false;
        return true;
    };
    render::SnapshotBeam d;
    d.kind = render::kBeamDrain;
    d.owner = 10;
    d.end_z_adjust = 6.0f;
    d.style.texture.clear();
    d.style.lightning = "Tractor_Beam";
    d.style.start_bone = "HP_Drain";
    d.style.end_bone = "B_Chest";
    render::SnapshotBeam d2 = d;
    d.target = 20;
    d2.target = 30;
    auto captured = std::make_shared<render::SimSnapshot>();
    f.held = captured;
    captured->beams = {d, d2};
    CHECK(render::beam_key(d) != render::beam_key(d2));
    {  // #728: Force_Lightning bolts are keyed per victim too, apart from a drain on the same victim
        render::SnapshotBeam l = d, l2 = d2;
        l.kind = l2.kind = render::kBeamForceLightning;
        CHECK(render::beam_key(l) != render::beam_key(l2) && render::beam_key(l) != render::beam_key(d));
    }
    {  // #1241: Hack / Repair bolts are keyed per target, apart from each other
        render::SnapshotBeam h = d, h2 = d2, rp = d;
        h.kind = h2.kind = render::kBeamHack;
        rp.kind = render::kBeamRepair;
        CHECK(render::beam_key(h) != render::beam_key(h2) && render::beam_key(h) != render::beam_key(rp));
    }
    const std::vector<render::BeamInstance> out = render::beams_from_frame(f, nullptr, bone);
    CHECK(out.size() == 2);
    if (out.size() == 2) {
        CHECK(out[0].continuous && out[0].start.x == 4.0f && out[0].start.z == 20.0f && out[0].end.x == 601.0f && out[0].end.z == 9.0f);
        CHECK(out[1].end.y == 500.0f && out[1].end.z == 6.0f);  // no B_Chest: centre + Ranged_Target_Z_Adjust
    }
    // geometry: bolts only, no ribbon / dots; without a lightning effect nothing is drawn
    const render::LightningLibrary lib = render::LightningLibrary::builtin();
    render::BeamAnimator an(1u);
    an.set_lightning(&lib);
    for (uint64_t k = 0; k < 20; ++k) an.step(k, out);
    render::OrbitCamera cam;
    cam.distance = 900.0f;
    const render::ViewMatrices view = render::make_view(cam, 640, 360, 10.0f, 7000.0f);
    render::BeamGeometry geo;
    geo.build(an.draws(), view);
    CHECK(geo.ribbons == 0 && geo.dots == 0 && geo.skipped == 0 && geo.bolts >= 2);
    for (const render::BeamGeometry::Batch& b : geo.batches) CHECK(!b.texture.empty());
    std::vector<render::BeamInstance> bare = out;
    for (render::BeamInstance& b : bare) b.style.lightning.clear();
    render::BeamAnimator an2(1u);
    an2.set_lightning(&lib);
    an2.step(0, bare);
    render::BeamGeometry g2;
    g2.build(an2.draws(), view);
    CHECK(g2.ribbons == 0 && g2.bolts == 0 && g2.skipped == 2 && g2.vertices.empty());
}

static void test_snapshot_fields() {
    render::SimSnapshot a, b;
    a.objects = {obj(1, 0, 0, 0, 0, 0), obj(2, 0, 100, 0, 0, 1)};
    b = a;
    CHECK(a.digest() == b.digest());
    render::SnapshotBeam sb;
    sb.kind = render::kBeamTractor;
    sb.owner = 1;
    sb.target = 2;
    sb.style = render::default_beam_style(render::kBeamTractor, {});
    b.beams.push_back(sb);
    CHECK(a.digest() != b.digest());
    render::SimSnapshot c = b;
    CHECK(b.digest() == c.digest());
    c.beams[0].style.width = 11.0f;
    CHECK(b.digest() != c.digest());
    c = b;
    c.beams[0].hardpoint = 3;
    CHECK(b.digest() != c.digest());
    render::InterpolatedFrame f;
    render::interpolate(&a, std::make_shared<const render::SimSnapshot>(b), 0.5f, render::InterpMode::Smooth, f);
    CHECK(f.events().beams.size() == 1 && f.events().beams[0].owner == 1 && f.events().beams[0].style.width == 10.0f);
    render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(a), 1.0f, render::InterpMode::Original, f);
    CHECK(f.events().beams.empty());
}

// ------------------------------------------------------------------------------------------------ #1294 cable rope
// docs/re/CABLE_ROPE.md: the Cable_Ability fields parsed per special (0x6f22f0 defaults), the rope (0x7b0180 links,
// 0x6f2490 end pull, 0x7b1800 update), the animator's states and the strip geometry.
static void test_cables() {
    namespace fs = std::filesystem;
    {  // BeamStyleTable: a Cable_Ability's fields (FoC Snowspeeder "Cable"), and the constructor defaults
        const fs::path tmp = fs::temp_directory_path() /
                             ("alamo_render_cables_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        const fs::path x = tmp / "Data" / "XML";
        std::error_code ec;
        fs::create_directories(x, ec);
        auto write = [](const fs::path& p, const std::string& s) {
            std::ofstream f(p, std::ios::binary);
            f << s;
        };
        write(x / "GameObjectFiles.xml", "<Game_Object_Files><File>Types.xml</File></Game_Object_Files>");
        write(x / "Types.xml",
              "<Objects><GroundVehicle Name=\"Speeder\"><Abilities SubObjectList=\"Yes\"><Cable_Ability Name=\"Cable\">"
              "<Cable_Width>2.5</Cable_Width><Cable_Fadeout_Time>5</Cable_Fadeout_Time><Cable_Render_Mode>ALPHA</Cable_Render_Mode>"
              "<Cable_Texture_Name>W_Cable.tga</Cable_Texture_Name><Drop_Phase_Duration>110</Drop_Phase_Duration>"
              "<Pull_Phase_Duration>140</Pull_Phase_Duration><Cable_Length_Fraction>0.62f</Cable_Length_Fraction>"
              "<Cable_End_Speed_Fraction>2.0f</Cable_End_Speed_Fraction></Cable_Ability></Abilities></GroundVehicle>"
              "<GroundVehicle Name=\"Mod_Speeder\"><Abilities SubObjectList=\"Yes\"><Cable_Ability Name=\"Mod_Cable\">"
              "<Cable_Render_Mode> Additive </Cable_Render_Mode><Cable_Texture_Name>Mod_Rope.tga</Cable_Texture_Name>"
              "</Cable_Ability></Abilities></GroundVehicle></Objects>");
        DirectoryProvider dp(path_to_utf8(tmp));
        objects::ObjectTypeDatabase db;
        (void)db.load(dp);
        objects::GameObjectTypes types;
        CHECK(types.build(db, &dp));
        render::BeamStyleTable styles;
        styles.build(types, {});
        const render::BeamStyle* c = styles.find(name_crc("Cable"));
        const render::BeamStyle* m = styles.find(name_crc("Mod_Cable"));
        CHECK(c && m);
        if (c && m) {
            // ledger: verifies Cable_Ability.Cable_Width
            // ledger: verifies Cable_Ability.Cable_Texture_Name
            // ledger: verifies Cable_Ability.Cable_Render_Mode
            CHECK(c->width == 2.5f && c->texture == "W_Cable.tga" && c->blend == 2);
            CHECK(c->cable_length_fraction == 0.62f && c->cable_end_speed_fraction == 2.0f && c->cable_drop == 110.0f && c->cable_pull == 140.0f);
            // the defaults (0x6f22f0): width 5, fractions 0.5, phases 180; ADDITIVE is the prim mode 1
            CHECK(m->width == 5.0f && m->texture == "Mod_Rope.tga" && m->blend == 1 && m->cable_length_fraction == 0.5f &&
                  m->cable_end_speed_fraction == 0.5f && m->cable_drop == 180.0f);
        }
        const render::BeamStyle d = render::default_beam_style(render::kBeamCable, {});
        CHECK(d.texture == "W_Cable.tga" && d.width == 5.0f && d.blend == 2 && d.dots == 0 && d.lightning.empty());
        fs::remove_all(tmp, ec);
    }
    {  // 0x7b0180: a point under 5 from the last is not laid; a link's rest = the laid distance x Cable_Length_Fraction
        // ledger: verifies Cable_Ability.Cable_Length_Fraction
        render::CableRope r;
        CHECK(r.add_point({0, 0, 0}, 1.0f, true) == 0 && r.links.empty());
        CHECK(r.add_point({3, 0, 0}, 0.62f, true) == 0 && r.particles.size() == 1);
        CHECK(r.add_point({10, 0, 0}, 0.62f, true) == 1 && r.links.size() == 1);
        CHECK_NEAR(r.links[0].rest, 6.2, 1e-5);
        // the update: a pinned pair stays; an unpinned particle falls under gravity and is pulled back by the link
        r.add_point({20, 0, 0}, 0.62f, false);
        r.gravity = render::kCableGravity;
        const Float3 before = r.point(2);
        r.step(1.0f / 30.0f);
        CHECK(r.point(0).x == 0.0f && r.point(1).x == 10.0f && r.point(2).z < before.z);
        for (int i = 0; i < 200; ++i) r.step(1.0f / 30.0f);
        CHECK(len3(r.point(1), r.point(2)) < 10.0f);  // pulled towards the rest length 6.2
        // the ground plane (0, 0, 1) at z: a particle below goes 0.5 under it
        r.plane = true;
        r.plane_z = 50.0f;
        r.step(1.0f / 30.0f);
        CHECK_NEAR(r.point(2).z, 49.5, 1e-4);
        // the colour fades white -> transparent by age / fade; finished once faded while fading
        r.age = 10.0f;
        r.fade = 0.0f;
        uint8_t col[4];
        r.color(col);
        CHECK(col[0] == 255 && col[3] == 255);
        r.fade = 40.0f;
        r.color(col);
        CHECK(col[3] == 191 && !r.finished());
        r.fading = true;
        r.age = 40.0f;
        r.color(col);
        CHECK(col[3] == 0 && r.finished());
    }
    {  // 0x6f2490: the end moves at most speed x 0.2 x Cable_End_Speed_Fraction towards the target, its height kept
        // ledger: verifies Cable_Ability.Cable_End_Speed_Fraction
        render::CableRope r;
        r.add_point({0, 0, 40}, 1.0f, true);
        render::cable_chase(r, 0, {100, 0, 0}, 5.0f, 2.0f, false, 0);
        CHECK_NEAR(r.point(0).x, 2.0, 1e-5);
        CHECK(r.point(0).z == 40.0f && r.point(0).y == 0.0f);
        render::cable_chase(r, 0, {100, 0, 0}, 5.0f, 0.5f, false, 0);
        CHECK_NEAR(r.point(0).x, 2.5, 1e-5);
        render::cable_chase(r, 0, {3, 0, 0}, 5.0f, 2.0f, false, 0);  // closer than one step: it reaches the target
        CHECK_NEAR(r.point(0).x, 3.0, 1e-5);
        // wrapping: half a step, mostly across the line to the target (0.9 across, 0.1 towards it); the side picks the way
        render::CableRope w0 = r, w1 = r;
        render::cable_chase(w0, 0, {103, 0, 0}, 5.0f, 2.0f, true, 0);
        render::cable_chase(w1, 0, {103, 0, 0}, 5.0f, 2.0f, true, 1);
        const Float3 a = w0.point(0), b = w1.point(0);
        CHECK_NEAR(len3(a, {3, 0, 40}), 1.0, 1e-4);
        CHECK(std::fabs(a.y) > 0.9f && a.x > 3.0f && a.y * b.y < 0.0f);
        // 0x6f3180 +0x154: the target right of the user's heading is side 1
        CHECK(render::cable_side({0, 0, 0}, {1, 0, 0}, {0, -10, 0}) == 1 && render::cable_side({0, 0, 0}, {1, 0, 0}, {0, 10, 0}) == 0);
    }
    {  // the animator: drop (a point per service while the user moves), pull (the last point at the user), wrap, let go
        render::BeamInstance b;
        b.key = 77;
        b.kind = render::kBeamCable;
        b.style = render::default_beam_style(render::kBeamCable, {});
        b.style.width = 2.5f;
        b.style.cable_length_fraction = 0.62f;
        b.style.cable_end_speed_fraction = 2.0f;
        b.style.cable_drop = 20.0f;
        b.style.cable_pull = 10.0f;
        b.end = {0, 0, 0};
        b.speed = 5.0f;
        b.phase = render::kCableDropping;
        render::CableAnimator an;
        uint64_t tick = 100;
        auto at = [](int32_t k) {  // the user circles the target at radius 60, 10 units per service
            const float t = static_cast<float>(k) * 10.0f / 60.0f;
            return Float3{60.0f * std::cos(t), 60.0f * std::sin(t), 30.0f};
        };
        b.start = at(0);
        b.counter = 0;
        an.step(tick, std::span<const render::BeamInstance>(&b, 1));
        const render::CableRope* r = an.rope(77);
        CHECK(r && r->particles.size() == 1 && r->plane && r->plane_z == 20.0f && r->gravity == -10.0f);
        CHECK(an.draws().size() == 1 && an.draws()[0].points.size() == 1);
        for (int32_t k = 1; k <= 20; ++k) {
            b.start = at(k);
            b.counter = k;
            an.step(++tick, std::span<const render::BeamInstance>(&b, 1));
        }
        r = an.rope(77);
        CHECK(r && r->particles.size() == 20 && r->links.size() == 19);  // drop: services 1..19 lay a point each
        if (r && r->particles.size() == 20) {
            CHECK(r->particles.back().pinned && !r->particles[10].pinned && r->particles[0].pinned);
            CHECK_NEAR(r->links[5].rest, 10.0f * 0.62f, 0.2f);  // the chord laid (about 10) x 0.62
            CHECK(std::hypot(r->point(0).x, r->point(0).y) < 60.0f);  // the end moved towards the target
        }
        const render::CableDraw& d = an.draws()[0];
        CHECK(d.points.size() == 20 && d.width == 2.5f && d.texture == "W_Cable.tga" && d.blend == 2 && d.color[3] == 255);
        b.start = at(21);
        b.counter = 21;  // pull: the last point follows the user
        an.step(++tick, std::span<const render::BeamInstance>(&b, 1));
        r = an.rope(77);
        CHECK(r && r->particles.size() == 20 && len3(r->point(19), at(21)) < 1e-4f && r->particles[0].pinned);
        b.phase = render::kCableWrapping;  // Drop + Pull: the last point is let go
        b.counter = 0;
        an.step(++tick, std::span<const render::BeamInstance>(&b, 1));
        r = an.rope(77);
        CHECK(r && !r->particles.back().pinned);
        // let go after the wrapping: fading over 70 s, then dropped
        an.step(++tick, {});
        r = an.rope(77);
        CHECK(r && r->fading && r->fade == 70.0f && !r->plane && !r->particles[0].pinned);
        for (int k = 0; k < 100 && an.size() > 0; ++k) {
            tick += 30;
            an.step(tick, {});
        }
        CHECK(an.size() == 0 && an.draws().empty());
        // geometry: a rope of three or more points is a strip in its blend's batch; fewer are skipped
        render::CableDraw c3;
        c3.points = {{0, 0, 0}, {10, 0, 0}, {20, 0, 0}};
        c3.texture = "W_Cable.tga";
        render::CableDraw c2 = c3;
        c2.points.pop_back();
        render::CableDraw add = c3;
        add.blend = 1;
        add.texture = "Rope.tga";
        render::OrbitCamera cam;
        const render::ViewMatrices v = render::make_view(cam, 640, 480, 1.0f, 5000.0f);
        render::BeamGeometry g;
        const render::CableDraw cd[] = {c3, c2, add};
        g.build({}, v, cd);
        CHECK(g.cables == 2 && g.skipped == 1 && g.batches.size() == 2 && g.vertices.size() == 12);
        if (g.batches.size() == 2) CHECK(g.batches[0].alpha && g.batches[0].texture == "W_Cable.tga" && !g.batches[1].alpha);
        if (g.vertices.size() == 12)  // 0x7b3bf0: U along the rope (stretched once), V 1 -> 0 across
            CHECK(g.vertices[0].uv[0] == 0.0f && g.vertices[4].uv[0] == 1.0f && g.vertices[2].uv[0] == 0.5f && g.vertices[0].uv[1] == 1.0f &&
                  g.vertices[1].uv[1] == 0.0f);
    }
    {  // SnapshotBeam -> BeamInstance: the cable ends at the target position (no z adjust) and carries its service inputs
        render::InterpolatedFrame f;
        f.objects = {obj(10, 0, 0, 0, 30, 0), obj(20, 1, 80, 0, 0, 1)};
        f.objects[0].facing = {0, 1, 0};
        render::SnapshotBeam cb;
        cb.kind = render::kBeamCable;
        cb.owner = 10;
        cb.target = 20;
        cb.phase = render::kCableWrapping;
        cb.counter = 7;
        cb.speed = 5.0f;
        cb.style = render::default_beam_style(render::kBeamCable, {});
        auto captured = std::make_shared<render::SimSnapshot>();
        f.held = captured;
        captured->beams = {cb};
        const std::vector<render::BeamInstance> out = render::beams_from_frame(f, nullptr, {});
        CHECK(out.size() == 1);
        if (out.size() == 1)
            CHECK(out[0].kind == render::kBeamCable && out[0].phase == render::kCableWrapping && out[0].counter == 7 && out[0].speed == 5.0f &&
                  out[0].heading.y == 1.0f && out[0].start.z == 30.0f && out[0].end.x == 80.0f && out[0].end.z == 0.0f);
        render::SimSnapshot a, b;
        a.beams = {cb};
        b = a;
        CHECK(a.digest() == b.digest());
        b.beams[0].counter = 8;
        CHECK(a.digest() != b.digest());
    }
}

// ------------------------------------------------------------------------------------------------ real abilities
namespace tc = alamo::tactical::combat;
namespace ta = alamo::tactical::abilities;

static uint32_t push_unit(tc::CombatData& cd, ta::AbilityData& ad, const tc::UnitDesc& u, ta::AbilityObjectDesc a) {
    cd.units.push_back(u);
    a.name = u.name;
    a.name_crc = name_crc(u.name);
    a.category_mask = u.category_mask;
    ad.objects.push_back(std::move(a));
    return static_cast<uint32_t>(cd.units.size() - 1);
}
static ta::UnitAbilityRecord gui_record(uint8_t type, float exp, float rech, const char* name) {
    ta::UnitAbilityRecord r;
    r.type = type;
    r.combat.ability_type = type;
    r.expiration_seconds = exp;
    r.recharge_seconds = rech;
    r.gui_activated_ability_name = name;
    r.gui_name_crc = name_crc(name);
    return r;
}
// An ability the user gives an order for, on any target.
static uint32_t add_special(ta::AbilityData& ad, const std::string& tag, const std::string& name, const std::string& fields) {
    const auto doc = alamo::data::XmlDocument::parse("<" + tag + " Name=\"" + name + "\">" + fields + "</" + tag + ">", "special.xml");
    ta::SpecialAbilityDesc s = ta::parse_special_ability(doc.root(), {});
    s.style = ta::ActivationStyle::UserInput;
    s.applicable_categories = ~uint64_t{0};
    ad.specials.push_back(std::move(s));
    return static_cast<uint32_t>(ad.specials.size() - 1);
}

namespace {
struct Sandbox {
    tc::CombatData cd;
    ta::AbilityData ad;
    std::unique_ptr<tc::CombatSystem> sys;
    std::unique_ptr<ta::AbilitySystem> ab;
    tactical::TreeSet trees{2};
    SimRng rng{4242u};
    uint32_t frame = 1;
    uint32_t sd = 0, corvette = 0, frigate = 0, boat = 0;

    Sandbox() {
        tc::ProjectileDesc laser;
        laser.name = "Laser";
        laser.max_speed = 60.0f;
        laser.damage = 2.0f;
        laser.category = tc::ProjectileCategory::Laser;
        tc::ProjectileDesc missile = laser;
        missile.name = "Missile";
        missile.category = tc::ProjectileCategory::Missile;
        missile.max_speed = 5.0f;
        missile.max_flight_distance = 5000.0f;
        cd.projectiles = {laser, missile};
        tc::HardpointDesc tb;
        tb.name = "HP_Tractor";
        tb.kind = tc::HardpointKind::TractorBeam;
        tb.health = 100.0f;
        tb.destroyable = tb.targetable = true;
        tc::HardpointDesc gen = tb;
        gen.name = "HP_Gen";
        gen.kind = tc::HardpointKind::ShieldGenerator;
        gen.attach_offset = {40, 0, 0};
        cd.hardpoints = {tb, gen};
        const uint32_t tractor_sp = add_special(ad, "Tractor_Beam_Attack_Ability", "Tractor",
                                                "<Activation_Max_Range>1000</Activation_Max_Range>"
                                                "<Target_Speed_Decrease_Percent>0.75</Target_Speed_Decrease_Percent>");
        const uint32_t ew_sp = add_special(ad, "Energy_Weapon_Attack_Ability", "EnergyWeapon",
                                           "<Activation_Max_Range>800</Activation_Max_Range><Damage_Per_Frame>50</Damage_Per_Frame>");
        const uint32_t ld_sp = add_special(ad, "Laser_Defense_Ability", "LaserDef",
                                           "<Defense_Duration_In_Secs>10</Defense_Duration_In_Secs><Protection_Radius>400</Protection_Radius>"
                                           "<Recharge_Time_In_Secs>0.25</Recharge_Time_In_Secs>"
                                           "<Projectile_Dist_Travelled>40</Projectile_Dist_Travelled>"
                                           "<Projectile_Types_Targeted>MISSILE</Projectile_Types_Targeted>");
        tc::UnitDesc u;
        u.name = "SD";
        u.tactical_health = 5000.0f;
        u.radius = 60.0f;
        u.category_mask = 8;
        u.hardpoints = {0};
        u.max_attack_distance = 1500.0f;
        ta::AbilityObjectDesc a;
        a.unit_abilities = {gui_record(ta::kTractorBeam, 0.0f, 5.0f, "Tractor"), gui_record(ta::kEnergyWeapon, 2.0f, 10.0f, "EnergyWeapon")};
        a.specials = {tractor_sp, ew_sp};
        sd = push_unit(cd, ad, u, a);
        tc::UnitDesc cv;
        cv.name = "Corvette";
        cv.tactical_health = 400.0f;
        cv.radius = 20.0f;
        cv.category_mask = 2;
        cv.hardpoints = {1};
        ta::AbilityObjectDesc ca;
        ca.unit_abilities = {gui_record(ta::kLaserDefense, 0.0f, 30.0f, "LaserDef")};
        ca.specials = {ld_sp};
        corvette = push_unit(cd, ad, cv, ca);
        tc::UnitDesc fr = cv;
        fr.name = "Frigate";
        fr.category_mask = 4;
        fr.hardpoints = {1, 1};
        frigate = push_unit(cd, ad, fr, ta::AbilityObjectDesc{});
        tc::UnitDesc mf;
        mf.name = "MissileBoat";
        mf.tactical_health = 50.0f;
        mf.radius = 5.0f;
        mf.category_mask = 1;
        mf.max_attack_distance = 3000.0f;
        mf.weapon_projectile = 1;
        mf.weapon_recharge = 1.0f;
        mf.weapon_pulse_count = 1;
        boat = push_unit(cd, ad, mf, ta::AbilityObjectDesc{});
        tc::CombatConfig cfg;
        cfg.inaccuracy_enabled = false;
        cfg.opportunity_fire = false;
        cfg.object_max_health_multiplier = 1.0f;
        cfg.hardpoint_health_multiplier = 1.0f;
        ta::AbilityConfig acfg;
        sys = std::make_unique<tc::CombatSystem>(cd, cfg, std::vector<tc::PlayerInfo>{tc::PlayerInfo{}, tc::PlayerInfo{}});
        ab = std::make_unique<ta::AbilitySystem>(*sys, ad, acfg);
        sys->bind_rng(&rng);
    }
    static tactical::Aabb box(tactical::Vec3 p, float r) { return {{p.x - r, p.y - r, p.z - r}, {p.x + r, p.y + r, p.z + r}}; }
    void add(tc::ObjectId id, uint32_t desc, int32_t owner, tactical::Vec3 pos) {
        tc::UnitSpawn s;
        s.id = id;
        s.desc = desc;
        s.owner = owner;
        s.position = pos;
        CHECK(ab->add_unit(s, desc, frame, rng));
        tactical::TreeMembership m;
        m.owner = owner;
        CHECK(trees.add(static_cast<tactical::EntityHandle>(id), box(pos, cd.units[desc].radius), 1u, m));
    }
    void tick() {
        ab->tick(frame, trees, rng);
        for (const tc::DeathEvent& d : sys->deaths()) trees.remove(static_cast<tactical::EntityHandle>(d.id));
        ++frame;
    }
    render::SimSnapshot snapshot(std::initializer_list<render::SnapshotObject> objs) const {
        render::SimSnapshot s;
        s.objects = objs;
        return s;
    }
};
}  // namespace

static test::StubBattleView beam_view(Sandbox& w) {
    test::StubBattleView v;
    v.combat = &*w.sys;
    v.beam_abilities = &*w.ab;
    v.frame_value = w.frame;
    return v;
}

static void test_apply_beams() {
    // tractor beam (30): applied special + its target
    {
        Sandbox w;
        w.add(1, w.sd, 0, {0, 0, 0});
        w.add(2, w.corvette, 1, {500, 0, 0});
        render::SimSnapshot snap = w.snapshot({obj(1, 0, 0, 0, 0, 0), obj(2, 1, 500, 0, 0, 1)});
        render::apply_beams(beam_view(w), snap, nullptr);
        CHECK(snap.beams.empty());  // nothing active
        const tc::ObjectId sd[] = {1};
        CHECK(w.ab->targeted_ability(sd, ta::kTractorBeam, 2, -1, w.frame) == 1);
        w.tick();
        w.tick();
        render::apply_beams(beam_view(w), snap, nullptr);
        CHECK(snap.beams.size() == 1);
        if (snap.beams.size() == 1) {
            const render::SnapshotBeam& b = snap.beams[0];
            CHECK(b.kind == 30 && b.owner == 1 && b.target == 2 && !b.fixed_end && b.hardpoint == -1 && b.frame == w.frame);
            CHECK(b.style.mode == 0 && b.style.dots == 4 && b.style.lightning == "Tractor_Beam" && b.style.start_bone == "HP_trac_bone");
        }
        // the style table's fields win over the GC fallbacks; Z adjust comes from the target's type
        render::BeamStyleTable styles;
        render::BeamStyle custom = render::default_beam_style(render::kBeamTractor, {});
        custom.width = 77.0f;
        styles.add(name_crc("Tractor"), custom);
        styles.set_z_adjust(1, 9.0f);
        render::apply_beams(beam_view(w), snap, &styles);
        CHECK(snap.beams.size() == 1 && snap.beams[0].style.width == 77.0f && snap.beams[0].end_z_adjust == 9.0f);
        // the target out of the snapshot (not drawn): no record
        render::SimSnapshot lone = w.snapshot({obj(1, 0, 0, 0, 0, 0)});
        render::apply_beams(beam_view(w), lone, nullptr);
        CHECK(lone.beams.empty());
        // released: the record disappears
        CHECK(w.ab->set_unit_ability_mode(sd, ta::kTractorBeam, false, w.frame) == 1);
        w.tick();
        w.tick();
        render::apply_beams(beam_view(w), snap, nullptr);
        CHECK(snap.beams.empty());
    }
    // energy weapon (31): the targeted hardpoint (the best one when nothing is ordered)
    {
        Sandbox w;
        w.add(1, w.sd, 0, {0, 0, 0});
        w.add(2, w.frigate, 1, {400, 0, 0});
        const tc::ObjectId sd[] = {1};
        CHECK(w.ab->targeted_ability(sd, ta::kEnergyWeapon, 2, -1, w.frame) == 1);
        w.tick();
        w.tick();
        render::SimSnapshot snap = w.snapshot({obj(1, 0, 0, 0, 0, 0), obj(2, 2, 400, 0, 0, 1)});
        snap.objects[1].hardpoint_count = 2;
        render::apply_beams(beam_view(w), snap, nullptr);
        CHECK(snap.beams.size() == 1);
        if (snap.beams.size() == 1) {
            const render::SnapshotBeam& b = snap.beams[0];
            CHECK(b.kind == 31 && b.owner == 1 && b.target == 2 && b.style.dots == 10 && b.style.dot_dir == 1 &&
                  b.style.lightning == "Piet_Energy_Weapon" && b.style.width == 30.0f);
            CHECK(b.hardpoint == w.sys->choose_target_hardpoint(1, 2) || b.hardpoint == w.sys->ordered_hardpoint(1));
            CHECK(b.hardpoint >= 0 && b.hardpoint < 2);
        }
    }
    // laser defense (56): (a) the event path (host reads AbilityEvent::Zap before clearing: end toward the shooter, [M]);
    // (b) the game path: the host's tick has cleared the event, the zap comes from two consecutive snapshots' projectiles
    // and ends exactly one flight step on from the vanished projectile's last position.
    {
        Sandbox w;
        w.add(1, w.corvette, 0, {0, -1000, 0});
        w.add(4, w.boat, 1, {0, -1500, 0});
        w.sys->order_attack(4, 1);
        const tc::ObjectId cv[] = {1};
        CHECK(w.ab->set_unit_ability_mode(cv, ta::kLaserDefense, true, w.frame) == 1);
        render::BeamStyleTable zstyles;  // Protection_Radius 400 comes from the type XML in the game
        render::BeamStyle zs = render::default_beam_style(render::kBeamLaserZap, {});
        zs.radius = 400.0f;
        zstyles.add(name_crc("LaserDef"), zs);
        render::SimSnapshot prev;
        bool have_prev = false;
        int events = 0, event_beams = 0, snapshot_beams = 0;
        for (int i = 0; i < 300 && snapshot_beams < 3; ++i) {
            w.tick();
            bool ev = false;
            for (const ta::AbilityEvent& e : w.ab->events())
                if (e.kind == ta::AbilityEventKind::Zap && e.id == 1) ev = true;
            events += ev ? 1 : 0;
            const tactical::Vec3 cp = w.sys->position(1);
            auto fresh = [&] {
                render::SimSnapshot snap = w.snapshot({obj(1, 1, cp.x, cp.y, cp.z, 0), obj(4, 3, 0, -1500, 0, 1)});
                for (size_t k = 0; k < w.sys->projectile_count(); ++k) {
                    const tc::ProjectileView v = w.sys->projectile(k);
                    if (!v.alive) continue;
                    render::SnapshotProjectile sp;
                    sp.serial = v.serial;
                    sp.desc = v.desc;
                    sp.owner = v.owner;
                    sp.shooter = v.shooter;
                    sp.position = {v.pos.x, v.pos.y, v.pos.z};
                    sp.direction = {v.dir.x, v.dir.y, v.dir.z};
                    sp.speed = v.speed;
                    snap.projectiles.push_back(sp);
                }
                return snap;
            };
            render::SimSnapshot a = fresh();
            render::apply_beams(beam_view(w), a, &zstyles);  // (a) event still pending
            for (const render::SnapshotBeam& b : a.beams)
                if (b.kind == 56) {
                    ++event_beams;
                    CHECK(ev && b.fixed_end && b.owner == 1 && b.style.mode == 0 && b.style.lifetime == 2);
                    const float dy = b.end.y - cp.y;
                    CHECK(dy < 0.0f && std::fabs(dy) <= 400.01f);  // 400 from the owner towards the shooter (the boat is at -y)
                }
            w.ab->clear_events();  // what TacticalBattle::tick does before the host captures
            render::SimSnapshot g = fresh();
            render::apply_beams(beam_view(w), g, &zstyles);
            CHECK(g.beams.empty());  // no event any more: nothing from the event path
            render::apply_battle_zaps(beam_view(w), g, have_prev ? &prev : nullptr, &zstyles);
            size_t zaps = 0;
            for (const render::SnapshotBeam& b : g.beams)
                if (b.kind == 56) {
                    ++zaps;
                    ++snapshot_beams;
                    CHECK(b.fixed_end && b.owner == 1 && b.frame == w.frame && b.style.lifetime == 2);
                    // exactly the vanished projectile's previous position + one step, inside Protection_Radius
                    bool match = false;
                    for (const render::SnapshotProjectile& p : prev.projectiles) {
                        const float ex = p.position.x + p.direction.x * p.speed, ey = p.position.y + p.direction.y * p.speed,
                                    ez = p.position.z + p.direction.z * p.speed;
                        match = match || (std::fabs(ex - b.end.x) < 1e-3f && std::fabs(ey - b.end.y) < 1e-3f && std::fabs(ez - b.end.z) < 1e-3f);
                    }
                    CHECK(match);
                    const float dx = b.end.x - cp.x, dy = b.end.y - cp.y, dz = b.end.z - cp.z;
                    CHECK(std::sqrt(dx * dx + dy * dy + dz * dz) <= 400.5f);
                }
            CHECK(zaps == (ev && have_prev ? 1u : 0u));  // a zap exactly on the ticks the sim zapped
            prev = g;
            have_prev = true;
        }
        CHECK(events >= 3 && event_beams >= 3 && snapshot_beams >= 3);
    }
}

// ------------------------------------------------------------------------------------------------ GPU
using Gpu = render::test::GpuCore;
using Offscreen = render::test::OffscreenWithDepth;  // alamo/render/offscreen.hpp

static bool render_frame(Gpu& g, render::Renderer& r, Offscreen& o, const render::ViewMatrices& vm, render::DrawStats& stats,
                         const float* clear) {
    rhi::Frame* f = g.ring.begin_frame();
    if (!f) return false;
    VkCommandBuffer cmd = f->cmd();
    const rhi::DeviceFns& fn = g.ctx.vkd();
    const rhi::AcquireResult acq = g.up.record_acquires(cmd);
    render::PassTarget pt;
    pt.color = o.color.handle;
    pt.color_view = o.color.view;
    pt.depth = o.depth.handle;
    pt.depth_view = o.depth.view;
    pt.extent = {o.w, o.h};
    std::memcpy(pt.clear, clear, sizeof pt.clear);
    pt.color_after = rhi::ImageState::TransferSrc;
    render::RecordOptions ro;
    ro.post = false;
    const bool drawn = r.render(*f, cmd, pt, vm, {}, render::DrawMode::Lit, ro, &stats, nullptr, {});
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {o.w, o.h, 1};
    fn.vkCmdCopyImageToBuffer(cmd, o.color.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, o.readback.handle, 1, &copy);
    const VkBufferMemoryBarrier2 hb = rhi::buffer_barrier(o.readback.handle, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                          VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    rhi::cmd_barrier(fn, cmd, {}, std::span<const VkBufferMemoryBarrier2>(&hb, 1));
    VkSemaphoreSubmitInfo wait = rhi::semaphore_info(g.up.timeline(), acq.wait_value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    rhi::FrameSubmit fs;
    if (acq.wait_value) fs.waits = {&wait, 1};
    if (!g.ring.end_frame(*f, fs)) return false;
    g.ring.wait_idle();
    g.alloc.invalidate(o.readback.alloc);
    return drawn;
}

// The beams on black with the shipped textures: lit pixels around each beam, tractor green, energy weapon orange, super
// laser green; PNG logs\render_beams.png.
static void test_beams_gpu(Gpu& g, [[maybe_unused]] const std::string& src_dir) {
    const std::string root = env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) {
        std::printf("beams gpu: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    if (const std::string eaw = env_or_empty("ALAMO_EAW_DATA"); !eaw.empty()) cfg.eaw_root = eaw;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    render::EffectCache effects(files.get());
    assets::AssetCache cache(*files, effects.model_load_options());
    jobs::JobSystem js;
    render::Renderer rr;
    render::RendererDesc rd;
    rd.color_format = VK_FORMAT_R8G8B8A8_UNORM;
    rd.effects = &effects;
    rd.js = &js;
    CHECK(rr.init(g.ctx, g.alloc, g.up, rd));
    rr.set_frame_ring(&g.ring);
    rr.set_lighting(render::Lighting::space_default());
    const render::TextureSource tex = [&](std::string_view n, assets::TextureRole r) { return cache.texture(n, r); };
    render::BeamConstants gc;
    {
        std::vector<uint8_t> xml;
        if (files->read("Data\\XML\\GameConstants.xml", xml)) CHECK(render::parse_beam_constants(xml, gc));
    }
    CHECK(gc.tractor.width == 10.0f && gc.tractor.color[1] == 75 && gc.energy.width == 30.0f);
    render::LightningLibrary lightning = render::LightningLibrary::builtin();
    {
        std::vector<uint8_t> xml;
        if (files->read("Data\\XML\\LightningEffectTypes.xml", xml)) CHECK(lightning.load(xml));
    }
    CHECK(lightning.find("Tractor_Beam") && lightning.find("Piet_Energy_Weapon") && lightning.find("Leech_Shields"));
    CHECK(rr.init_beams(tex, &lightning) && render::renderer_core(rr).beams_ready());
    Offscreen o;
    CHECK(o.create(g, 960, 540));
    render::OrbitCamera cam;
    cam.target = {0, 0, 0};
    cam.yaw = 0.0f;
    cam.pitch = 1.5f;
    cam.distance = 600.0f;
    cam.fov_x = render::tactical_fov_x(55.0f, 960.0f / 540.0f);
    const render::ViewMatrices v = render::make_view(cam, o.w, o.h, 10.0f, 7000.0f);
    // tractor (y = +120), energy weapon (y = 0), super laser (y = -120), zap (y = -200), all 400 long along X
    render::BeamInstance beams[4] = {make_beam(render::kBeamTractor, {-200, 120, 0}, {200, 120, 0}, gc),
                                     make_beam(render::kBeamEnergyWeapon, {-200, 0, 0}, {200, 0, 0}, gc),
                                     make_beam(render::kBeamSuperLaser, {-200, -120, 0}, {200, -120, 0}, gc),
                                     make_beam(render::kBeamLaserZap, {-200, -200, 0}, {200, -200, 0}, gc)};
    for (int i = 0; i < 4; ++i) beams[i].key = static_cast<uint64_t>(i + 1);
    beams[3].continuous = false;
    const float clear[4] = {0, 0, 0, 1};
    render::DrawStats st;
    uint64_t tick = 0;
    bool done = false;
    for (int k = 0; k < 300 && !done; ++k) {
        rr.set_beams(beams, tick);  // the tractor / energy weapon animate over the loop; the zap lives 2 ticks
        CHECK(render_frame(g, rr, o, v, st, clear));
        done = k > 2 && st.beam_pending == 0 && st.beam_ribbons >= 3;
        rr.wait_pipelines();
        if (k > 2) ++tick;
    }
    std::printf("beams gpu: %u ribbons, %u dots, %u bolts, %u pending; %zu vertices, %zu batches\n", st.beam_ribbons, st.beam_dots, st.beam_bolts,
                st.beam_pending, render::renderer_core(rr).last_beam_geometry().vertices.size(), render::renderer_core(rr).last_beam_geometry().batches.size());
    CHECK(st.beam_ribbons >= 3 && st.beam_pending == 0 && st.beam_dots >= 14);
    const std::vector<uint8_t> px = o.pixels();
    CHECK(render::write_png_rgba(::alamo::test::artifact_dir() + "/render_beams.png", o.w, o.h, [&] {
        std::vector<uint8_t> p = px;
        for (size_t i = 3; i < p.size(); i += 4) p[i] = 255;
        return p;
    }()));
    auto region = [&](float wx, float wy, double (&sum)[3]) {
        const render::Float4 c = v.view_proj * render::Float4{wx, wy, 0.0f, 1.0f};
        const int cx = static_cast<int>((c.x / c.w + 1.0f) * 0.5f * static_cast<float>(o.w));
        const int cy = static_cast<int>((1.0f - c.y / c.w) * 0.5f * static_cast<float>(o.h));
        size_t lit = 0;
        sum[0] = sum[1] = sum[2] = 0;
        for (int y = cy - 14; y <= cy + 14; ++y)
            for (int x = cx - 40; x <= cx + 40; ++x) {
                if (x < 0 || y < 0 || x >= static_cast<int>(o.w) || y >= static_cast<int>(o.h)) continue;
                const uint8_t* q = px.data() + 4 * (static_cast<size_t>(y) * o.w + static_cast<size_t>(x));
                for (int ch = 0; ch < 3; ++ch) sum[ch] += q[ch];
                lit += (q[0] + q[1] + q[2]) > 30 ? 1u : 0u;
            }
        return lit;
    };
    double s[3];
    CHECK(region(0.0f, 120.0f, s) > 20 && s[1] > s[0]);        // tractor: dark green (0, 75, 0) dominates
    CHECK(region(0.0f, 0.0f, s) > 20 && s[0] > s[2]);          // energy weapon: orange (255, 75, 0)
    CHECK(region(0.0f, -120.0f, s) > 20 && s[1] > s[0]);       // super laser: green (0, 237, 119)
    // no beams: nothing drawn, the pass is skipped
    rr.set_beams({}, tick + 40);  // past the zap lifetime; the super laser enters its continuation
    rr.set_beams({}, tick + 80);  // and ends it
    render::DrawStats st2;
    CHECK(render_frame(g, rr, o, v, st2, clear));
    CHECK(st2.beam_ribbons == 0 && st2.beam_pending == 0);
    const std::vector<uint8_t> px2 = o.pixels();
    size_t lit2 = 0;
    for (size_t i = 0; i < px2.size(); i += 4) lit2 += (px2[i] + px2[i + 1] + px2[i + 2]) > 8 ? 1u : 0u;
    CHECK(lit2 == 0);
    // #1294 a Cable_Ability rope (FoC "Cable": W_Cable.tga, width 2.5, ALPHA): the user runs along y = 60 from x = -200, a
    // point laid per service; drawn with Engine\PrimAlpha over a grey clear
    {
        render::BeamInstance cb;
        cb.key = 1000;
        cb.kind = render::kBeamCable;
        cb.style = render::default_beam_style(render::kBeamCable, {});
        cb.style.width = 2.5f;
        cb.style.cable_length_fraction = 0.62f;
        cb.style.cable_end_speed_fraction = 2.0f;
        cb.style.cable_drop = 110.0f;
        cb.style.cable_pull = 140.0f;
        cb.phase = render::kCableDropping;
        cb.speed = 5.0f;
        cb.end = {0, -100, -20};
        const float grey[4] = {0.5f, 0.5f, 0.5f, 1.0f};
        uint64_t ct = tick + 120;
        render::DrawStats sc;
        for (int32_t k = 0; k <= 40; ++k) {
            cb.start = {-200.0f + 10.0f * static_cast<float>(k), 60.0f, 0.0f};
            cb.counter = k;
            rr.set_beams(std::span<const render::BeamInstance>(&cb, 1), ct++);
        }
        bool drawn = false;
        for (int k = 0; k < 100 && !drawn; ++k) {
            rr.set_beams(std::span<const render::BeamInstance>(&cb, 1), ct);  // the same tick: no service, the rope holds still
            CHECK(render_frame(g, rr, o, v, sc, grey));
            drawn = sc.beam_cables == 1 && sc.beam_pending == 0;
            rr.wait_pipelines();
        }
        const render::BeamGeometry& cg = render::renderer_core(rr).last_beam_geometry();
        std::printf("cable gpu: %u cables, %u pending; %zu vertices, %zu batches (alpha %d)\n", sc.beam_cables, sc.beam_pending, cg.vertices.size(),
                    cg.batches.size(), cg.batches.empty() ? -1 : int{cg.batches[0].alpha});
        CHECK(drawn && cg.batches.size() == 1 && cg.batches[0].alpha && cg.vertices.size() >= 2 * 30);
        const std::vector<uint8_t> pc = o.pixels();
        CHECK(render::write_png_rgba(::alamo::test::artifact_dir() + "/render_cable.png", o.w, o.h, [&] {
            std::vector<uint8_t> p = pc;
            for (size_t i = 3; i < p.size(); i += 4) p[i] = 255;
            return p;
        }()));
        size_t changed = 0;  // pixels the rope changed from the grey clear
        for (size_t i = 0; i < pc.size(); i += 4)
            changed += (std::abs(int{pc[i]} - 128) + std::abs(int{pc[i + 1]} - 128) + std::abs(int{pc[i + 2]} - 128)) > 12 ? 1u : 0u;
        std::printf("cable gpu: %zu pixels changed\n", changed);
        CHECK(changed > 100);
        rr.set_beams({}, ct + 1);  // let go: it fades over 35 s, then is dropped
        for (int k = 0; k < 60; ++k) rr.set_beams({}, ct + 2 + 30 * static_cast<uint64_t>(k));
        render::DrawStats s3;
        CHECK(render_frame(g, rr, o, v, s3, clear));
        CHECK(s3.beam_cables == 0);
    }
    // #319 waypoint lines (no beams): a dashed line 400 long at y = -60 and a solid one at y = 60, PrimAlpha (255, 128, 128, 128)
    {
        render::WaypointLine wl[2];
        wl[0].points = {{-200, -60, 0}, {200, -60, 0}};
        wl[0].dash = 5.0f;
        wl[0].gap = 5.0f;
        wl[1].points = {{-200, 60, 0}, {0, 60, 0}, {200, 60, 0}};
        render::DrawStats sw;
        bool ok = false;
        for (int k = 0; k < 100 && !ok; ++k) {
            rr.set_waypoint_lines(wl);
            CHECK(render_frame(g, rr, o, v, sw, clear));
            ok = sw.waypoint_pieces > 0 && sw.beam_pending == 0;
            rr.wait_pipelines();
        }
        std::printf("waypoint lines gpu: %u lines, %u pieces, %u pending\n", sw.waypoint_lines, sw.waypoint_pieces, sw.beam_pending);
        CHECK(sw.waypoint_lines == 2 && sw.waypoint_pieces == 40 + 2 && sw.beam_pending == 0);
        const std::vector<uint8_t> pw = o.pixels();
        CHECK(render::write_png_rgba(::alamo::test::artifact_dir() + "/render_waypoint_lines.png", o.w, o.h, [&] {
            std::vector<uint8_t> p = pw;
            for (size_t i = 3; i < p.size(); i += 4) p[i] = 255;
            return p;
        }()));
        // per screen row across the line: the lit pixels and their colour
        auto across = [&](float wx, float wy, int& lit, int& r, int& gch) {
            const render::Float4 c = v.view_proj * render::Float4{wx, wy, 0.0f, 1.0f};
            const int cx = static_cast<int>((c.x / c.w + 1.0f) * 0.5f * static_cast<float>(o.w));
            const int cy = static_cast<int>((1.0f - c.y / c.w) * 0.5f * static_cast<float>(o.h));
            lit = r = gch = 0;
            for (int x = cx - 6; x <= cx + 6; ++x) {  // yaw 0: world X runs down the screen, so the line crosses a screen row
                if (x < 0 || cy < 0 || x >= static_cast<int>(o.w) || cy >= static_cast<int>(o.h)) continue;
                const uint8_t* q = pw.data() + 4 * (static_cast<size_t>(cy) * o.w + static_cast<size_t>(x));
                if (q[0] + q[1] + q[2] > 30) {
                    ++lit;
                    r = std::max(r, int{q[0]});
                    gch = std::max(gch, int{q[1]});
                }
            }
        };
        int solid_rows = 0, solid_max_px = 0, dash_rows = 0, samples = 0, r = 0, gc2 = 0;
        for (float x = -150.0f; x <= 150.0f; x += 1.0f) {
            int lit = 0;
            across(x, 60.0f, lit, r, gc2);
            solid_rows += lit > 0 ? 1 : 0;
            solid_max_px = std::max(solid_max_px, lit);
            if (lit > 0) CHECK(r > gc2 + 30 && r >= 100 && r <= 160);  // (255, 128, 128) at alpha 128 over black: about (128, 64, 64)
            across(x, -60.0f, lit, r, gc2);
            dash_rows += lit > 0 ? 1 : 0;
            ++samples;
        }
        std::printf("waypoint lines gpu: solid lit on %d of %d rows (at most %d px across), dashed lit in %d\n", solid_rows, samples, solid_max_px,
                    dash_rows);
        CHECK(solid_rows == samples && solid_max_px <= 2);  // unbroken, one pixel thick (two where it straddles columns)
        CHECK(dash_rows > samples * 3 / 10 && dash_rows < samples * 7 / 10);  // dashes 5 on, 5 off
        rr.set_waypoint_lines({});
        render::DrawStats s0;
        CHECK(render_frame(g, rr, o, v, s0, clear));
        CHECK(s0.waypoint_pieces == 0);
    }
    o.destroy(g);
}

ALAMO_TEST_MAIN("alamo_render_beams_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    log::set_min_level(log::Level::Error);
    const std::string src_dir = ALAMO_RENDER_SOURCE_DIR;
    if (alamo::test::run_synthetic_part()) {
        test_constants_and_styles();
        test_geometry();
        test_animation();
        test_geometry_build();
        test_frame_resolution();
        test_drain_beams();  // vis1 t08
        test_snapshot_fields();
        test_cables();  // #1294
        test_apply_beams();
        test_waypoint_lines();  // #319
    }
    if (alamo::test::run_retail_vulkan_part()) {
        const bool strict = render::setup_validation_env(src_dir);
        {
            rhi::Loader probe;
            if (!probe.open()) {
                std::printf("SKIP gpu: no Vulkan loader\n");
                std::printf(g_fail ? "alamo_render_beams_tests: %d failure(s)\n" : "alamo_render_beams_tests: OK (cpu)\n", g_fail);
                return g_fail ? 1 : 0;
            }
        }
        Gpu g;
        rhi::ContextDesc cd;
        cd.app_name = "alamo_render_beams_tests";
        cd.validation = strict ? rhi::Validation::Required : rhi::Validation::IfAvailable;
        if (!g.ctx.init(cd)) {
            std::printf("SKIP gpu: no suitable Vulkan 1.3 device\n");
            std::printf(g_fail ? "alamo_render_beams_tests: %d failure(s)\n" : "alamo_render_beams_tests: OK (cpu)\n", g_fail);
            return g_fail || strict ? 1 : 0;
        }
        rhi::FrameRingDesc fd;
        fd.frames_in_flight = 2;
        fd.uniform_bytes = 16ull << 20;
        fd.recording_threads = jobs::JobSystem::default_worker_count() + 1;
        CHECK(g.alloc.init(g.ctx) && g.up.init(g.ctx, g.alloc) && g.ring.init(g.ctx, g.alloc, fd));
        test_beams_gpu(g, src_dir);
        g.ring.shutdown();
        g.up.shutdown();
        g.alloc.shutdown();
        CHECK(rhi::report_shutdown(g.ctx).clean());
    }
    std::printf(g_fail ? "alamo_render_beams_tests: %d failure(s)\n" : "alamo_render_beams_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
