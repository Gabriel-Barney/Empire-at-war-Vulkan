// alamo_render_jam_tests - Phase 4 R5 t05 sensor jamming visual (legacy docs/re/ABILITY_VISUALS.md section 3). No GPU, no game data.
//   * jam_blob_visible: allies always; others only with Show_Blob_To_Enemies and not fogged; dying / contained / faded jammers
//     and non-positive radii draw nothing
//   * jam_blobs over an InterpolatedFrame: centre = the jammer object's position, half size = radius (side 2 r), material and
//     Blob_Color carried over, ascending jammer id, missing objects skipped
//   * jam_blob_model / jam_blob_instance: unit quad with the MeshAlpha effect, BaseTexture + Diffuse, scale r, lift in z
//   * snapshot plumbing: SnapshotJamming::is_jammed, digest sensitivity (and unchanged when empty), interpolate() retains it
//   * vis1 t06 AbilityFxTracker (ability_fx.hpp): state effects once per (target, percent), one-shots with their own
//     fx_seq until Particle_Lifetime_Frames pass or the target leaves, missing targets skipped
//   * vis1 t08 heal_range_blobs (selected local-player owners only) and the snapshot's heal blobs / world effects
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "alamo/core/log.hpp"
#include "alamo/render/ability_fx.hpp"
#include "alamo/render/jam_fx.hpp"
#include "alamo/terrain/placement.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/test/blob_quad.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;

using ::alamo::test::g_fail;

static render::SnapshotObject object(objects::ObjectId id, int32_t owner, float x, float y, float z, uint8_t flags = 0, float fade = 1.0f) {
    render::SnapshotObject o;
    o.id = id;
    o.owner = owner;
    o.position = {x, y, z};
    o.flags = flags;
    o.fade = fade;
    return o;
}

static render::SnapshotJammer jammer(objects::ObjectId id, int32_t owner, float radius, bool allied, bool enemies = false) {
    render::SnapshotJammer j;
    j.id = id;
    j.owner = owner;
    j.radius = radius;
    j.allied = allied;
    j.show_to_enemies = enemies;
    j.blob_material = "Sensor_Jamming_Blob";
    j.blob_color[0] = 200.0f / 255.0f;
    j.blob_color[1] = 50.0f / 255.0f;
    j.blob_color[2] = 200.0f / 255.0f;
    j.blob_color[3] = 128.0f / 255.0f;
    return j;
}

static void test_visibility() {
    const render::SnapshotObject plain = object(1, 0, 0, 0, 0);
    const render::SnapshotObject fogged = object(1, 1, 0, 0, 0, render::kSnapFogHidden);
    // Allies always see it (also a fogged / stealthed own jammer: the fog rule only guards the enemy case).
    CHECK(render::jam_blob_visible(jammer(1, 0, 300, true), &plain));
    CHECK(render::jam_blob_visible(jammer(1, 0, 300, true), &fogged));
    // Enemies: only with Show_Blob_To_Enemies, and not while the jammer is fogged for the local player.
    CHECK(!render::jam_blob_visible(jammer(1, 1, 300, false), &plain));
    CHECK(render::jam_blob_visible(jammer(1, 1, 300, false, true), &plain));
    CHECK(!render::jam_blob_visible(jammer(1, 1, 300, false, true), &fogged));
    // Missing / dying / contained / corpse / faded jammers and bad radii draw nothing.
    CHECK(!render::jam_blob_visible(jammer(1, 0, 300, true), nullptr));
    const render::SnapshotObject dying = object(1, 0, 0, 0, 0, render::kSnapDying);
    CHECK(!render::jam_blob_visible(jammer(1, 0, 300, true), &dying));
    const render::SnapshotObject contained = object(1, 0, 0, 0, 0, render::kSnapContained);
    const render::SnapshotObject corpse = object(1, 0, 0, 0, 0, render::kSnapCorpse);
    const render::SnapshotObject faded = object(1, 0, 0, 0, 0, 0, 0.0f);
    CHECK(!render::jam_blob_visible(jammer(1, 0, 300, true), &contained));
    CHECK(!render::jam_blob_visible(jammer(1, 0, 300, true), &corpse));
    CHECK(!render::jam_blob_visible(jammer(1, 0, 300, true), &faded));
    CHECK(!render::jam_blob_visible(jammer(1, 0, 0, true), &plain));
    CHECK(!render::jam_blob_visible(jammer(1, 0, -5, true), &plain));
    CHECK(!render::jam_blob_visible(jammer(1, 0, std::nanf(""), true), &plain));
}

static render::InterpolatedFrame make_frame() {
    render::InterpolatedFrame f;
    f.objects = {object(2, 0, 10, 20, 5), object(5, 1, -30, 40, 0), object(9, 1, 1, 2, 3, render::kSnapFogHidden), object(12, 0, 7, 7, 7)};
    auto captured = std::make_shared<render::SimSnapshot>();
    f.held = captured;
    captured->jamming.jammers = {jammer(2, 0, 300, true),                 // ally: drawn
                                 jammer(5, 1, 1000, false),               // enemy, no Show_Blob_To_Enemies: hidden
                                 jammer(9, 1, 150, false, true),          // enemy shown, but fogged: hidden
                                 jammer(11, 0, 100, true),                // object missing: skipped
                                 jammer(12, 0, 50, true, true)};          // ally: drawn
    captured->jamming.jammed = {5, 12};
    return f;
}

static void test_blobs() {
    const render::InterpolatedFrame f = make_frame();
    const std::vector<render::JamBlob> blobs = render::jam_blobs(f);
    CHECK(blobs.size() == 2);
    if (blobs.size() == 2) {
        CHECK(blobs[0].jammer == 2 && blobs[1].jammer == 12);  // ascending jammer id
        CHECK(blobs[0].center.x == 10.0f && blobs[0].center.y == 20.0f && blobs[0].center.z == 5.0f);
        CHECK(blobs[0].half_size == 300.0f && blobs[1].half_size == 50.0f);  // side 2 x radius
        CHECK(blobs[0].material == "Sensor_Jamming_Blob");
        CHECK(std::fabs(blobs[0].color[0] - 200.0f / 255.0f) < 1e-6f && std::fabs(blobs[0].color[3] - 128.0f / 255.0f) < 1e-6f);
    }
    CHECK(render::jam_blobs(render::InterpolatedFrame{}).empty());
    // Is_Jammed list.
    const auto& j = f.current().jamming;
    CHECK(j.is_jammed(5) && j.is_jammed(12) && !j.is_jammed(2) && !j.is_jammed(99));
}

static void test_model() {
    terrain::ShadowBlobMaterial mat;
    mat.name = "Sensor_Jamming_Blob";
    mat.texture = "i_circle00.tga";
    mat.mode = terrain::RenderMode::Alpha;
    const float color[4] = {200.0f / 255.0f, 50.0f / 255.0f, 200.0f / 255.0f, 128.0f / 255.0f};
    const std::shared_ptr<assets::ModelAsset> m = render::jam_blob_model(mat, color);
    CHECK(m && m->submeshes.size() == 1 && m->meshes.size() == 1 && m->skeleton.names.size() == 1);
    if (m && m->submeshes.size() == 1) {
        const assets::Submesh& sm = m->submeshes[0];
        CHECK(sm.vertex_count == 4 && sm.index_count == 6 && sm.vertices.size() == 4 * 64);
        CHECK(alamo::test::matches_blob_quad(*m));
        CHECK(sm.material.effect == "MeshAlpha.fx");
        const assets::MaterialParam* tex = sm.material.find("BaseTexture");
        const assets::MaterialParam* dif = sm.material.find("Diffuse");
        CHECK(tex && tex->type == assets::ParamType::Texture && tex->texture == "i_circle00.tga");
        CHECK(dif && dif->type == assets::ParamType::Float4 && std::fabs(dif->value.w - color[3]) < 1e-6f && std::fabs(dif->value.x - color[0]) < 1e-6f);
        // Unit square: the instance scale gives the side 2 r.
        assets::StaticVertex v0{}, v2{};
        std::memcpy(&v0, sm.vertices.data(), sizeof v0);
        std::memcpy(&v2, sm.vertices.data() + 2 * 64, sizeof v2);
        CHECK(v0.position[0] == -1.0f && v0.position[1] == -1.0f && v2.position[0] == 1.0f && v2.position[1] == 1.0f);
    }
    // A material without a texture falls back to the vanilla blob texture.
    terrain::ShadowBlobMaterial bare;
    bare.name = "x";
    const std::shared_ptr<assets::ModelAsset> m2 = render::jam_blob_model(bare, color);
    CHECK(m2 && m2->submeshes[0].material.find("BaseTexture") && m2->submeshes[0].material.find("BaseTexture")->texture == render::kJamBlobFallbackTexture);

    render::GpuModel gm;
    render::JamBlob b;
    b.center = {10, 20, 5};
    b.half_size = 300.0f;
    const render::Instance in = render::jam_blob_instance(gm, b);
    CHECK(in.model == &gm);
    CHECK(in.transform.m[0][0] == 300.0f && in.transform.m[1][1] == 300.0f && in.transform.m[2][2] == 300.0f);
    CHECK(in.transform.m[0][3] == 10.0f && in.transform.m[1][3] == 20.0f && in.transform.m[2][3] == 5.0f + render::kJamBlobLift);
    CHECK(in.light_scale.w == 1.0f);
}

static void test_snapshot() {
    render::SimSnapshot a;
    a.objects = {object(2, 0, 10, 20, 5)};
    const uint64_t base = a.digest();
    render::SimSnapshot b = a;
    CHECK(b.digest() == base);  // an empty jamming section leaves the digest as it was
    b.jamming.jammed = {2};
    const uint64_t with_jammed = b.digest();
    CHECK(with_jammed != base);
    render::SimSnapshot c = a;
    c.jamming.jammers = {jammer(2, 0, 300, true)};
    const uint64_t with_jammer = c.digest();
    CHECK(with_jammer != base && with_jammer != with_jammed);
    render::SimSnapshot d = c;
    d.jamming.jammers[0].radius = 301.0f;
    CHECK(d.digest() != with_jammer);
    d = c;
    d.jamming.jammers[0].show_to_enemies = true;
    CHECK(d.digest() != with_jammer);
    d = c;
    d.jamming.jammers[0].blob_color[3] = 0.25f;
    CHECK(d.digest() != with_jammer);
    CHECK(c.digest() == with_jammer);  // deterministic
    render::SimSnapshot e = a;  // R5 stealth radar filter ids: hashed, ordered lookup
    e.jamming.stealthed = {2};
    CHECK(e.digest() != base && e.digest() != with_jammed && e.jamming.is_stealthed(2) && !e.jamming.is_stealthed(3));

    // interpolate() carries the section through, in both modes.
    for (render::InterpMode mode : {render::InterpMode::Original, render::InterpMode::Smooth}) {
        render::InterpolatedFrame f;
        render::interpolate(&a, std::make_shared<const render::SimSnapshot>(c), 0.5f, mode, f);
        CHECK(f.current().jamming.jammers.size() == 1 && f.current().jamming.jammers[0].id == 2 && f.current().jamming.jammers[0].radius == 300.0f);
        render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(b), 1.0f, mode, f);
        CHECK(f.current().jamming.jammers.empty() && f.current().jamming.jammed.size() == 1 && f.current().jamming.is_jammed(2));
    }
    // The particle variant is an ordinary attached effect.
    static_assert(render::kEffectJamming != render::kEffectLua && render::kEffectJamming >= render::kEffectAbilityBase + 76);
}

// vis1 t06 (ABILITY_PARTICLES §10): the ability particle tracker over plain inputs.
static void test_ability_fx() {
    auto snap_with = [](std::initializer_list<objects::ObjectId> ids) {
        render::SimSnapshot s;
        for (objects::ObjectId id : ids) s.objects.push_back(object(id, 0, 0, 0, 0));
        return s;
    };
    render::AbilityFxTracker t;
    // frame 10: Earthquake dust on 2 from two appliers (one system), infection on 3, a heal spark on 2 (30 frames) and a
    // stun particle on missing 9 (skipped)
    render::AbilityFxInput in;
    in.frame = 10;
    in.states.push_back({2, render::kEffectTargetState, "Earthquake_Dust_Particles", ""});
    in.states.push_back({2, render::kEffectTargetState, "Earthquake_Dust_Particles", ""});
    in.states.push_back({3, render::kEffectInfection, "Infection_Particle_Effect", "B_HEAD, ROOT"});
    in.shots.push_back({10, 2, "Shield_Sparks_Medium", "B_TURRET, TURRET_00", 30});
    in.shots.push_back({10, 9, "Stunned_Infantry", "B_HEAD", 300});
    render::SimSnapshot s = snap_with({1, 2, 3});
    t.apply(in, s, nullptr);
    CHECK(s.effects.size() == 3 && t.live() == 1);
    auto count = [](const render::SimSnapshot& snap, auto pred) {
        return std::count_if(snap.effects.begin(), snap.effects.end(), pred);
    };
    CHECK(count(s, [](const render::SnapshotEffect& e) { return e.id == 2 && e.percent == render::kEffectTargetState && e.fx_seq == 0; }) == 1);
    CHECK(count(s, [](const render::SnapshotEffect& e) {
              return e.id == 3 && e.percent == render::kEffectInfection && e.bone == "B_HEAD, ROOT" && e.asset == "Infection_Particle_Effect";
          }) == 1);
    CHECK(count(s, [](const render::SnapshotEffect& e) { return e.id == 2 && e.fx_seq == 1 && e.asset == "Shield_Sparks_Medium" && e.frame == 10; }) == 1);
    // frame 39: the spark still listed (no new input); a second spark on 3 gets its own sequence number
    render::AbilityFxInput in2;
    in2.frame = 39;
    in2.shots.push_back({39, 3, "Shield_Sparks_Medium", "", 30});
    s = snap_with({1, 2, 3});
    t.apply(in2, s, nullptr);
    CHECK(s.effects.size() == 2 && count(s, [](const render::SnapshotEffect& e) { return e.fx_seq == 1; }) == 1 &&
          count(s, [](const render::SnapshotEffect& e) { return e.id == 3 && e.fx_seq == 2; }) == 1);
    // frame 40: the first spark's lifetime is over (10 + 30); a no-lifetime shot on 1 lasts until 1 leaves
    render::AbilityFxInput in3;
    in3.frame = 40;
    in3.shots.push_back({40, 1, "Corrupt_Systems_Effect", "", 0});
    s = snap_with({1, 2, 3});
    t.apply(in3, s, nullptr);
    CHECK(s.effects.size() == 2 && count(s, [](const render::SnapshotEffect& e) { return e.fx_seq == 1; }) == 0);
    render::AbilityFxInput later;
    later.frame = 5000;
    s = snap_with({1, 2});
    t.apply(later, s, nullptr);
    CHECK(s.effects.size() == 1 && s.effects[0].id == 1 && s.effects[0].fx_seq == 3 && t.live() == 1);
    s = snap_with({2});
    t.apply(later, s, nullptr);
    CHECK(s.effects.empty() && t.live() == 0);
    t.reset();
    CHECK(t.live() == 0 && t.visual_serial == 0);
    // a no-lifetime one-shot is kept once per target and asset (no pile-up from a repeated trigger)
    render::AbilityFxInput rep;
    rep.frame = 6000;
    rep.shots.push_back({6000, 1, "Corrupt_Systems_Effect", "", 0});
    rep.shots.push_back({6000, 1, "Corrupt_Systems_Effect", "", 0});
    rep.shots.push_back({6000, 1, "Other_Effect", "", 0});
    s = snap_with({1});
    t.apply(rep, s, nullptr);
    t.apply(rep, s, nullptr);
    CHECK(t.live() == 2);
}

// Force_Healing range blobs (§8) only under a selected, drawable owner of the local player, colour alpha 1; the
// snapshot's heal blobs and world effects reach the digest and the interpolated frame.
static void test_heal_blobs_and_world_effects() {
    render::InterpolatedFrame f;
    f.objects = {object(1, 0, 10, 20, 0), object(2, 1, 50, 0, 0), object(3, 0, 90, 0, 0, render::kSnapDying), object(4, 0, 0, 0, 0)};
    render::SnapshotJammer h = jammer(1, 0, 5.0f, true);
    h.blob_material = "Reinforcement_Point_Radius_Overlay";
    auto captured = std::make_shared<render::SimSnapshot>();
    f.held = captured;
    captured->jamming.heal_blobs = {h, jammer(2, 1, 5.0f, false), jammer(3, 0, 5.0f, true), jammer(4, 0, 5.0f, true)};
    const uint32_t sel[] = {1, 2, 3};  // 4 is not selected, 2 is not ours, 3 is dying
    std::vector<render::JamBlob> b = render::heal_range_blobs(f, sel, 0);
    CHECK(b.size() == 1);
    if (b.size() == 1) {
        CHECK(b[0].jammer == 1 && b[0].center.x == 10.0f && b[0].center.y == 20.0f && b[0].half_size == 5.0f);
        CHECK(b[0].material == "Reinforcement_Point_Radius_Overlay" && b[0].color[0] == 200.0f / 255.0f && b[0].color[3] == 1.0f);
    }
    CHECK(render::heal_range_blobs(f, {}, 0).empty() && render::heal_range_blobs(f, sel, 1).size() == 1);
    render::SimSnapshot s;
    s.objects = f.objects;
    const uint64_t d0 = s.digest();
    s.jamming.heal_blobs = {h};
    const uint64_t d1 = s.digest();
    render::SimWorldEffect w;
    w.key = render::shield_penetration_key(4);
    w.asset = "p_Shield_Penetration_Generic.alo";
    w.position = {500, 0, 3};
    s.world_effects = {w};
    const uint64_t d2 = s.digest();
    CHECK(d0 != d1 && d1 != d2);
    render::InterpolatedFrame out;
    render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s), 1.0f, render::InterpMode::Original, out);
    CHECK(out.events().world_effects.size() == 1 && out.events().world_effects[0].key == ((4ull << 8) | 2u) && out.current().jamming.heal_blobs.size() == 1);
    // #76 t08: the pitch and the anchor take part in the digest once set
    s.world_effects[0].use_rotation = true;
    const uint64_t d3 = s.digest();
    s.world_effects[0].anchor = 4;
    CHECK(d3 != d2 && s.digest() != d3);
}

// #76 t08 (TRU1_A_RE_ANSWERS A2 [H]): the penetration particle takes the dome normal's angles (0x20acd0) with pitch + 90.
static void test_shield_penetration_pose() {
    using V3 = decltype(render::SimWorldEffect{}.facing);
    float r[3] = {};
    const auto pose = [&](V3 n) { render::shield_penetration_pose(n, r); };
    const auto is = [&](float a, float b, float c) { return std::fabs(r[0] - a) < 1e-4f && std::fabs(r[1] - b) < 1e-4f && std::fabs(r[2] - c) < 1e-4f; };
    pose({1, 0, 0});  // level along +X: yaw 0, pitch 0 + 90
    CHECK(is(0, 90, 0));
    pose({0, 0, 1});  // the dome top: yaw left 0 (x = y = 0), pitch -90 + 90
    CHECK(is(0, 0, 0));
    pose({0, -1, 0});  // x = z = 0: the pitch left 0, + 90; yaw -90 -> 270
    CHECK(is(0, 90, 270));
    const float h = 1.0f / std::sqrt(2.0f);
    pose({h, 0, h});  // 45 degrees up: pitch -45 + 90
    CHECK(is(0, 45, 0));
    pose({-h, 0, -h});  // 45 degrees down, facing -X: yaw 180, pitch 45 + 90
    CHECK(is(0, 135, 180));
    // the drawn up axis (model +Z, column 2 of the placement transform) lies along the normal
    for (const V3 n : {V3{1, 0, 0}, V3{h, 0, h}, V3{0, -0.8f, 0.6f}, V3{-0.6f, 0.0f, -0.8f}, V3{0.48f, 0.64f, 0.6f}}) {
        pose(n);
        const float o[3] = {0, 0, 0};
        const assets::Mat3x4 m = terrain::placement_transform(o, r, 1.0f);
        CHECK(std::fabs(m.m[0][2] - n.x) < 1e-5f && std::fabs(m.m[1][2] - n.y) < 1e-5f && std::fabs(m.m[2][2] - n.z) < 1e-5f);
    }
}

ALAMO_TEST_MAIN("alamo_render_jam_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    log::set_min_level(log::Level::Error);
    test_visibility();
    test_blobs();
    test_model();
    test_snapshot();
    test_ability_fx();
    test_heal_blobs_and_world_effects();  // vis1 t08
    test_shield_penetration_pose();       // #76 t08
    if (g_fail) {
        std::printf("alamo_render_jam_tests: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("alamo_render_jam_tests: all passed\n");
    return 0;
}
