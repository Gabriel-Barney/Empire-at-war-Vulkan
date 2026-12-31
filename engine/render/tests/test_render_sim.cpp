// alamo_render_sim_tests - R1 sim -> render snapshot (no framework; non-zero exit on failure).
//   * math: lerp / facing nlerp / tick alpha / object_transform (= terrain::placement_transform for yaw)
//   * SnapshotBuffer double buffering, interpolate() original vs smooth
//   * S7 t05 attitude: object_transform pitch + roll (FIGHTER_FLYING §1.1), fill_snapshot, angle interpolation
//   * read-only: the synthetic map for 600 ticks with and without a snapshot + interpolation + instance build
//     after every tick -> identical per-tick CRC logs; the store digest is unchanged by a capture
//   * thread determinism: snapshot digests per tick identical for 0/1/4/N workers and serial building
//   * #812 snapshot fill: fill_snapshot from a hand-built battle view (StubBattleView) = the separate calls in the old order
//   * instance conversion: transform, team colour (B.3), LOD_Bias, fade, background split, sticky hardpoints
//   * GPU (skipped without a Vulkan 1.3 device): the synthetic sim map drawn offscreen (debug boxes, unlit)
//     with 0 validation messages, PNG logs/render_sim_synthetic.png; the CRC log of that run = the headless one
//   * real data (ALAMO_FOC_DATA): FoC _SPACE_PLANET_CORELLIA_PIRACY and _LAND_PLANET_BYSS_KIDNAPPING, 600 ticks
//     with / without snapshots (GameTypeResolver type table) -> identical CRC logs
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <latch>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/jobs/crc_recorder.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/jobs/scratch.hpp"
#include "alamo/render/lighting.hpp"
#include "alamo/render/map_scene.hpp"
#include "alamo/render/png.hpp"
#include "alamo/render/sim_session.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/render/sim_beams.hpp"
#include "alamo/render/sim_view.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/render/transient_effects.hpp"
#ifdef ALAMO_SIM_HAVE_BATTLES
#include "alamo/render/ability_fx.hpp"     // #812
#include "alamo/render/hardpoints.hpp"     // kEngineGlow*
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
#include "alamo/render/anim/anim_pose_cache.hpp"
#endif
#include "alamo/render/snapshot_fill.hpp"  // #812 the one snapshot fill
#include "alamo/core/sim_rng.hpp"                   // #1203
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/tree_set.hpp"  // #1203 live hull
#include "alamo/test/memory_files.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"  // #1294
#include "alamo/tactical/abilities/ability_system.hpp"  // #1294 AbilityVisualKind
#endif
#include "alamo/rhi/rhi.hpp"
#include "alamo/terrain/placement.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/vfs/vfs.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/render/test/gpu.hpp"
#include "test_render_common.hpp"

using namespace alamo;
namespace fs = std::filesystem;

using ::alamo::test::g_fail;

using ::alamo::test::env_or_empty;

static bool near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) <= eps; }

// ------------------------------------------------------------------------------------------- math
static void test_math() {
    CHECK(render::interp_lerp(2.0f, 6.0f, 0.25f) == 3.0f);
    const Vec3 a{1, 0, 0}, b{0, 1, 0};
    const Vec3 h = render::interp_facing(a, b, 0.5f);
    CHECK(near(h.x, 0.70710678f) && near(h.y, 0.70710678f) && h.z == 0.0f);
    const Vec3 opp = render::interp_facing(a, Vec3{-1, 0, 0}, 0.5f);  // degenerate -> b
    CHECK(opp.x == -1.0f && opp.y == 0.0f);
    CHECK(render::tick_alpha(1000, 1000, 33) == 0.0f);
    CHECK(near(render::tick_alpha(1011, 1000, 33), 11.0f / 33.0f));
    CHECK(render::tick_alpha(1040, 1000, 33) == 1.0f);
    CHECK(near(render::tick_alpha(5, 0xFFFFFFF0u, 33), 21.0f / 33.0f));  // wrap
    CHECK(render::tick_alpha(7, 3, 0) == 1.0f);
    // object_transform of the facing (cos yaw, sin yaw, 0) == placement_transform of yaw.
    for (float yaw : {0.0f, 37.0f, 90.0f, 181.5f, 300.0f}) {
        const float r = yaw * 0.017453292519943295f;
        const float pos[3] = {10, -20, 5}, rot[3] = {0, 0, yaw};
        const assets::Mat3x4 p = terrain::placement_transform(pos, rot, 2.5f);
        const assets::Mat3x4 o = render::object_transform({10, -20, 5}, {std::cos(r), std::sin(r), 0}, 2.5f);
        bool same = true;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j) same = same && near(p.m[i][j], o.m[i][j], 1e-4f);
        CHECK(same);
    }
    const assets::Mat3x4 z = render::object_transform({0, 0, 0}, {0, 0, 0}, 1.0f);  // zero facing -> identity
    CHECK(z.m[0][0] == 1.0f && z.m[1][1] == 1.0f && z.m[2][2] == 1.0f);
    const assets::Mat3x4 up = render::object_transform({0, 0, 0}, {0, 0, 2}, 1.0f);  // straight up: orthonormal
    CHECK(near(up.m[2][1], -1.0f) && near(up.m[0][0] * up.m[0][0] + up.m[1][0] * up.m[1][0] + up.m[2][0] * up.m[2][0], 1.0f));
}

// ----------------------------------------------------------------------------- buffer + interpolate
static render::SnapshotObject obj(int32_t id, float x, float fade = 1.0f) {
    render::SnapshotObject o;
    o.id = id;
    o.type = 0;
    o.position = {x, 2 * x, 0};
    o.facing = {1, 0, 0};
    o.health = x;
    o.fade = fade;
    return o;
}

static void test_buffer_interp() {
    render::SnapshotBuffer buf;
    CHECK(!buf.latest().curr && !buf.latest().prev);
    auto s1 = std::make_shared<render::SimSnapshot>();
    s1->tick = 1;
    s1->objects = {obj(1, 0), obj(2, 10), obj(4, 100)};
    auto s2 = std::make_shared<render::SimSnapshot>();
    s2->tick = 2;
    s2->muzzles.push_back({1, "Muzzle_A"});
    s2->hardpoint_destroyed = {1};
    s2->objects = {obj(1, 4), obj(3, 50), obj(4, 104, 0.0f)};
    s2->objects[0].facing = {0, 1, 0};
    buf.publish(s1);
    CHECK(buf.latest().curr == s1 && !buf.latest().prev);
    buf.publish(s2);
    const render::SnapshotBuffer::Pair p = buf.latest();
    CHECK(p.prev == s1 && p.curr == s2 && buf.published() == 2);
    CHECK(s2->find(3) == &s2->objects[1] && s2->find(2) == nullptr);

    render::InterpolatedFrame f;
    render::interpolate(p.prev.get(), p.curr, 0.25f, render::InterpMode::Original, f);
    CHECK(f.objects.size() == 3 && f.objects[0].position.x == 4.0f && f.objects[2].fade == 0.0f && f.tick == 2);
    render::interpolate(p.prev.get(), p.curr, 0.25f, render::InterpMode::Smooth, f);
    CHECK(f.current().hardpoint_destroyed.data() == s2->hardpoint_destroyed.data());
    CHECK(f.events().muzzles.data() == s2->muzzles.data());
    CHECK(f.objects.size() == 3);                                               // id 2 (gone) dropped
    CHECK(f.objects[0].position.x == 1.0f && f.objects[0].position.y == 2.0f);  // 0 -> 4 at 0.25
    CHECK(f.objects[0].facing.x > f.objects[0].facing.y && near(std::hypot(f.objects[0].facing.x, f.objects[0].facing.y), 1.0f));
    CHECK(f.objects[1].id == 3 && f.objects[1].position.x == 50.0f);            // new this tick: current state
    CHECK(f.objects[2].position.x == 101.0f && f.objects[2].fade == 0.75f);     // dying: fades out over the tick
    render::interpolate(p.prev.get(), p.curr, 7.0f, render::InterpMode::Smooth, f);  // clamped to 1 = current
    CHECK(f.alpha == 1.0f && f.objects[0].position.x == 4.0f);
    render::interpolate(p.prev.get(), p.curr, std::nanf(""), render::InterpMode::Smooth, f);
    CHECK(f.alpha == 1.0f);
    render::interpolate(nullptr, p.curr, 0.0f, render::InterpMode::Smooth, f);  // no previous: current
    CHECK(f.objects[0].position.x == 4.0f);
    buf.clear();
    CHECK(!buf.latest().curr);

    // The frame itself keeps the tick alive and a new sample discards the old cursor override.
    auto next = std::make_shared<render::SimSnapshot>();
    next->beams.emplace_back().style.bones = {"Left", "Right"};
    const auto digest = next->digest();
    const auto sample = render::snapshot_sample(*next);
    const size_t bytes = render::snapshot_bytes(*next);
    next->beams[0].style.bones[1] = "RightGun";
    CHECK(next->digest() != digest && render::snapshot_bytes(*next) == bytes + 3);
    CHECK(render::snapshot_sample(*next) == sample);  // sampling skips nested strings
    next->jamming.stealthed.push_back(3);
    CHECK(render::snapshot_sample(*next) != sample);
    std::weak_ptr<const render::SimSnapshot> active = next;
    render::apply_transient_effects_to_frame(f, {});
    CHECK(f.events().muzzles.empty() && s2->muzzles.size() == 1);
    render::interpolate(nullptr, std::move(next), 1.0f, render::InterpMode::Original, f);
    CHECK(!active.expired() && f.events().beams.size() == 1);
    render::interpolate(nullptr, p.curr, 1.0f, render::InterpMode::Original, f);
    CHECK(active.expired() && f.events().muzzles.size() == 1);
}

// movement attitude (fighter / flyer roll and pitch) - transform, snapshot fill, digest, interpolation.
static Vec3 column(const assets::Mat3x4& m, int c) { return {m.m[0][c], m.m[1][c], m.m[2][c]}; }
static bool near3v(const Vec3& a, const Vec3& b, float eps = 1e-5f) {
    return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}

static void test_attitude() {
    // pitch 0 = exactly the roll-only transform; the SnapshotObject overload = the explicit one.
    const assets::Mat3x4 r0 = render::object_transform({1, 2, 3}, {0.6f, 0.8f, 0}, 2.0f, 0.4f);
    const assets::Mat3x4 r1 = render::object_transform({1, 2, 3}, {0.6f, 0.8f, 0}, 2.0f, 0.4f, 0.0f);
    CHECK(std::memcmp(&r0, &r1, sizeof r0) == 0);
    render::SnapshotObject so;
    so.position = {1, 2, 3};
    so.facing = {0.6f, 0.8f, 0};
    so.roll = 0.4f;
    so.pitch = -0.3f;
    const assets::Mat3x4 a0 = render::object_transform(so, 2.0f), a1 = render::object_transform({1, 2, 3}, {0.6f, 0.8f, 0}, 2.0f, 0.4f, -0.3f);
    CHECK(std::memcmp(&a0, &a1, sizeof a0) == 0);
    // FIGHTER_FLYING §1.1: orientation (R, P, Y) on the level facing (cos Y, sin Y, 0) = yaw, then pitch about the left
    // axis (positive = nose down), then roll about the forward axis (right-handed): nose = (cY cP, sY cP, -sP), left =
    // Rz(Y) (sR sP, cR, sR cP), up = Rz(Y) (cR sP, -sR, cR cP). Model columns: X = left, -Y = nose, Z = up.
    for (const float yd : {0.0f, 30.0f, 135.0f, -100.0f})
        for (const float pd : {0.0f, 20.0f, -35.0f, 89.0f, 100.0f})
            for (const float rd : {0.0f, -45.0f, 70.0f, 190.0f}) {
                const float Y = yd * 0.017453292f, P = pd * 0.017453292f, R = rd * 0.017453292f;
                const float cy = std::cos(Y), sy = std::sin(Y), cp = std::cos(P), sp = std::sin(P), cr = std::cos(R), sr = std::sin(R);
                const assets::Mat3x4 m = render::object_transform({5, 6, 7}, {cy, sy, 0}, 1.0f, R, P);
                auto yaw = [&](Vec3 v) { return Vec3{v.x * cy - v.y * sy, v.x * sy + v.y * cy, v.z}; };
                const Vec3 nose{cy * cp, sy * cp, -sp};
                const Vec3 y = column(m, 1);
                CHECK(near3v(Vec3{-y.x, -y.y, -y.z}, nose, 2e-5f));
                CHECK(near3v(column(m, 0), yaw({sr * sp, cr, sr * cp}), 2e-5f));
                CHECK(near3v(column(m, 2), yaw({cr * sp, -sr, cr * cp}), 2e-5f));
                CHECK(m.m[0][3] == 5.0f && m.m[1][3] == 6.0f && m.m[2][3] == 7.0f);
            }
    // Sign conventions: a left turn banks negative (§3.2) -> the left wing (model +X) goes down; positive pitch noses down.
    const assets::Mat3x4 bank = render::object_transform({0, 0, 0}, {1, 0, 0}, 1.0f, -0.5f, 0.0f);
    CHECK(column(bank, 0).z < -0.4f && near3v(column(bank, 1), {-1, 0, 0}));
    const assets::Mat3x4 dive = render::object_transform({0, 0, 0}, {1, 0, 0}, 1.0f, 0.0f, 0.5f);
    CHECK(column(dive, 1).z > 0.4f && near3v(column(dive, 0), {0, 1, 0}));  // nose (-Y) below the horizon, wings level

    render::SimSnapshot s;
    s.objects = {obj(1, 0)};
    const uint64_t d = s.digest();
    s.objects[0].pitch = 0.21f;
    CHECK(s.digest() != d);

    // interp_angle: the shorter way across +-pi; an in-range step is exactly interp_lerp.
    CHECK(render::interp_angle(0.25f, 0.75f, 0.3f) == render::interp_lerp(0.25f, 0.75f, 0.3f));
    CHECK(render::interp_angle(-1.0f, 2.0f, 0.5f) == render::interp_lerp(-1.0f, 2.0f, 0.5f));
    CHECK(near(render::interp_angle(3.0f, -3.0f, 0.5f), 3.14159265f, 1e-4f));
    CHECK(near(render::interp_angle(-3.0f, 3.0f, 0.25f), -3.0f - 0.25f * (6.2831853f - 6.0f), 1e-4f));
    CHECK(std::isnan(render::interp_angle(1.0f, std::nanf(""), 0.5f)));  // non-finite step -> b

    // Smooth interpolation: roll / pitch blended the shorter way; a fold (facing reversed while pitched) is not blended.
    render::SimSnapshot p0, p1;
    p0.objects = {obj(1, 0), obj(2, 0)};
    p1.objects = {obj(1, 0), obj(2, 0)};
    p0.objects[0].roll = 3.0f;
    p1.objects[0].roll = -3.0f;
    p0.objects[0].pitch = 0.1f;
    p1.objects[0].pitch = 0.3f;
    p0.objects[1].pitch = 1.55f;  // nose near straight down ...
    p0.objects[1].roll = 0.2f;
    p1.objects[1].facing = {-1, 0, 0};  // ... then folded: yaw + 180, roll + 180, pitch back below 90
    p1.objects[1].pitch = 1.5f;
    p1.objects[1].roll = 0.2f - 3.14159265f;
    render::InterpolatedFrame f;
    render::interpolate(&p0, std::make_shared<const render::SimSnapshot>(p1), 0.5f, render::InterpMode::Smooth, f);
    CHECK(near(std::fabs(f.objects[0].roll), 3.14159265f, 1e-4f) && near(f.objects[0].pitch, 0.2f));
    CHECK(f.objects[1].facing.x == -1.0f && f.objects[1].pitch == 1.5f && f.objects[1].roll == p1.objects[1].roll);
    render::interpolate(&p0, std::make_shared<const render::SimSnapshot>(p1), 0.5f, render::InterpMode::Original, f);
    CHECK(f.objects[0].roll == -3.0f && f.objects[0].pitch == 0.3f);
}

// Int-B consumers: sim-attached effects (damaged smoke).
static void test_effects() {
    render::SimSnapshot s;
    s.objects = {obj(1, 0), obj(3, 1), obj(5, 2)};
    const uint64_t d0 = s.digest();
    const std::vector<render::SnapshotEffect> fx = {
        {5, "P_SMOKE_A", 75, 10}, {3, "P_SMOKE_B", 75, 11}, {4, "P_GONE", 75, 12}, {5, "P_SMOKE_A", 50, 13}, {1, "", 75, 14}};
    render::set_snapshot_effects(s, fx);
    // id 4 not in the snapshot and the empty asset dropped; ascending id, report order kept within an id.
    CHECK(s.effects.size() == 3 && s.effects[0].id == 3 && s.effects[1].id == 5 && s.effects[1].percent == 75 &&
          s.effects[2].id == 5 && s.effects[2].percent == 50);
    CHECK(s.digest() != d0);
    render::InterpolatedFrame f;
    render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s), 1.0f, render::InterpMode::Smooth, f);
    CHECK(f.current().effects.size() == 3 && f.current().effects[0].asset == "P_SMOKE_B");
}

// ------------------------------------------------------------------------------------ sim runs
namespace {
struct FakeModels final : render::SimModelSource {
    const render::GpuModel* model = nullptr;
    const render::SnapshotTypeTable* table = nullptr;
    const render::GpuModel* type_model(objects::TypeIndex t) override {
        return table && table->valid(t) && !(*table)[t].model.empty() ? model : nullptr;
    }
    const render::GpuModel* named_model(const std::string&) override { return nullptr; }
};
}  // namespace

static bool near3(const assets::Float3& a, float x, float y, float z, float eps = 1e-3f) {
    return std::fabs(a.x - x) < eps && std::fabs(a.y - y) < eps && std::fabs(a.z - z) < eps;
}

// Projectiles (CombatSystem flat table -> SimSnapshot::projectiles -> instances) and ALO bone billboards.
namespace {
struct FakeProjectileView {
    uint32_t serial = 0, desc = 0;
    int32_t owner = -1;
    int32_t shooter = -1;
    struct V {
        float x, y, z;
    } pos{0, 0, 0}, dir{1, 0, 0};
    float speed = 0.0f;
    bool alive = true;
};
}  // namespace

// #2262 (0x375380 [H]): a type has the model of the mode's own field or none. A planetary gun (land model only) is no
// snapshot object in space, so nothing draws it and the radar has no unit for it; on land it is drawn. The typed view
// and the map resolver agree.
static void test_mode_models() {
    test::MemoryFiles files;
    files.add_object_types(
              "<Objects><SpecialStructure Name=\"Gun\"><Land_Model_Name>gun.alo</Land_Model_Name></SpecialStructure>"
              "<SpaceUnit Name=\"Ship\"><Space_Model_Name>ship.alo</Space_Model_Name><Galactic_Model_Name>icon.alo</Galactic_Model_Name>"
              "</SpaceUnit></Objects>");
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(files) && types.build(raw, &files));
    data::GameDatabase db;
    (void)db.load(files);  // the other lists are absent
    const render::GameTypeResolver resolver(db);
    const objects::TypeIndex gun = types.resolve_name("Gun"), ship = types.resolve_name("Ship");
    CHECK(gun != objects::kNone && ship != objects::kNone);
    if (gun == objects::kNone || ship == objects::kNone) return;
    for (const objects::ModeKind mode : {objects::ModeKind::Space, objects::ModeKind::Land}) {
        const bool space = mode == objects::ModeKind::Space;
        objects::ObjectStore store(mode, objects::StoreKind::Primary, types);
        for (const objects::TypeIndex t : {gun, ship}) {
            objects::SpawnParams sp;
            sp.type = t;
            store.create(sp);
        }
        for (const render::GameTypeResolver* r : {static_cast<const render::GameTypeResolver*>(nullptr), &resolver}) {
            render::SnapshotTypeTable table;
            table.build(types, mode, r);
            CHECK(table[gun].model == (space ? "" : "gun.alo") && table[ship].model == (space ? "ship.alo" : ""));
            render::SimSnapshot snap;
            render::build_snapshot(store, 1, 1, table, snap);
            CHECK(snap.objects.size() == 1 && snap.objects[0].type == (space ? ship : gun));
        }
    }
}

static void test_projectiles(const render::SyntheticSimWorld& w) {
    render::SnapshotTypeTable table;
    table.build(w.types, objects::ModeKind::Space);
    const objects::TypeIndex frig = w.types.resolve_name("Sim_Frigate");
    CHECK(frig != objects::kNone);
    // set_snapshot_projectiles: dead ones dropped, ascending serial, desc -> type mapping (out of range -> kNone).
    render::SimSnapshot s0, s1;
    std::vector<FakeProjectileView> v = {{9, 0, 1, 5, {10, 0, 0}, {1, 0, 0}, 10.0f, true},
                                         {4, 1, 0, 6, {0, 0, 0}, {0, 1, 0}, 5.0f, true},
                                         {6, 0, 0, 6, {0, 0, 0}, {0, 1, 0}, 5.0f, false}};
    const std::vector<objects::TypeIndex> types = {frig};
    const uint64_t d0 = s1.digest();
    render::set_snapshot_projectiles(s1, v, types);
    CHECK(s1.projectiles.size() == 2 && s1.projectiles[0].serial == 4 && s1.projectiles[1].serial == 9);
    CHECK(s1.projectiles[0].type == objects::kNone && s1.projectiles[1].type == frig && s1.projectiles[1].shooter == 5);
    CHECK(s1.digest() != d0);
    v[0].pos = {0, 0, 0};
    render::set_snapshot_projectiles(s0, std::span<const FakeProjectileView>(v.data(), 1), types);
    // Smooth interpolation by serial; serial 4 is new (current position); Original = current positions.
    render::InterpolatedFrame f;
    render::interpolate(&s0, std::make_shared<const render::SimSnapshot>(s1), 0.25f, render::InterpMode::Smooth, f);
    CHECK(f.projectiles.size() == 2 && std::fabs(f.projectiles[1].position.x - 2.5f) < 1e-5f && f.projectiles[0].position.x == 0.0f);
    render::interpolate(&s0, std::make_shared<const render::SimSnapshot>(s1), 0.25f, render::InterpMode::Original, f);
    CHECK(f.projectiles.size() == 2 && f.projectiles[1].position.x == 10.0f);
    // Not custom-rendered: object transform (the model's nose -Y along the direction, Scale_Factor) with the type's model.
    render::GpuModel box;
    box.asset = render::debug_box_model("BOX", 1.0f);
    box.uid = 777;
    table.set_model(frig, "BOX");
    render::SnapshotProjectile p;
    p.type = frig;
    p.position = {100, 0, 0};
    p.direction = {0, 1, 0};
    CHECK(near3(render::projectile_transform(p, &table[frig]).transform_dir({0, -1, 0}), 0, table[frig].scale, 0));
    render::Laser laser;
    CHECK(!render::projectile_laser(p, table[frig], laser));
    // Builder: model projectiles after the objects; fogged ones are hidden.
    FakeModels models;
    models.model = &box;
    models.table = &table;
    render::SimInstanceBuilder b(table);
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s1), 1.0f, render::InterpMode::Original, f);
    b.build(f, models, main, bg, &st);
    CHECK(st.projectiles == 2 && st.projectiles_drawn == 1 && main.size() == 1 && b.lasers().empty());  // serial 4 has no type
    // legacy docs/re/PROJECTILE_NEBULA_DRAW.md 1: Projectile_Custom_Render 1 / 2 never use the ALO (the model is dropped) and become a
    // procedural laser centred on the position along the flight direction - drawn even though no model is resident.
    table.set_projectile_render(frig, 2, 5.0f, 10.0f, 2, 0);
    table.set_projectile_color(frig, 139, 230, 104, 255);
    CHECK(table[frig].model.empty());
    CHECK(render::projectile_laser(p, table[frig], laser) && laser.kind == render::LaserKind::Kite && laser.width == 5.0f &&
          std::fabs(laser.length - 10.0f * table[frig].scale) < 1e-5f && laser.slot_col == 2 && laser.color[1] == 230);
    CHECK(near3(laser.position, 100, 0, 0) && near3(laser.direction, 0, 1, 0));
    models.model = nullptr;  // no ALO for the type
    b.build(f, models, main, bg, &st);
    CHECK(st.projectiles_drawn == 1 && st.projectiles_lasers == 1 && main.empty() && b.lasers().size() == 1);
    table.set_projectile_render(frig, 1, 1.2f, 12.0f, 0, 0);
    b.build(f, models, main, bg, &st);
    CHECK(b.lasers().size() == 1 && b.lasers()[0].kind == render::LaserKind::Beam);
    models.model = &box;
    table.set_projectile_render(frig, 0, 0.0f, 0.0f);
    table.set_model(frig, "BOX");
    auto fog = std::make_shared<render::FogFrameInput>();
    fog->valid = true;
    fog->width = fog->height = 2;
    fog->x0 = fog->y0 = -50;
    fog->x1 = fog->y1 = 50;
    fog->cell_w = fog->cell_h = 50;
    fog->state.assign(4, 0);  // all fogged
    fog->fade.assign(4, 0);
    s1.fog = fog;
    render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s1), 1.0f, render::InterpMode::Original, f);
    b.build(f, models, main, bg, &st);
    CHECK(st.projectiles_fogged == 2 && st.projectiles_drawn == 0 && main.empty());
}

static void test_billboards() {
    // A disc facing -Y at the parent origin (planet Glow): sun_glow moves it along the sun by distance x parent scale
    // and turns its -Y face to the camera; the column lengths stay.
    assets::Mat3x4 parent;
    for (int i = 0; i < 3; ++i) parent.m[i][i] = 2.0f;
    parent.m[0][3] = 10.0f;
    assets::Mat3x4 world = parent;
    const assets::Float3 eye{10, -100, 1}, right{1, 0, 0}, up{0, 0, 1}, fwd{0, 1, 0}, sun{0, 0, 1};
    const assets::Mat3x4 g = render::billboard_world(world, 6, parent, 0.5f, eye, right, up, fwd, sun);
    CHECK(near3(g.translation(), 10, 0, 1));                 // parent origin + sun x 0.5 x 2
    CHECK(near3(g.transform_dir({0, -1, 0}), 0, -2, 0));     // -Y towards the camera, scale 2 kept
    // sun: at eye + sun x distance x scale.
    CHECK(near3(render::billboard_world(world, 7, parent, 3.0f, eye, right, up, fwd, sun).translation(), 10, -100, 7));
    // none / wind: unchanged; parallel: camera axes.
    CHECK(near3(render::billboard_world(world, 0, parent, 1.0f, eye, right, up, fwd, sun).translation(), 10, 0, 0));
    const assets::Mat3x4 par = render::billboard_world(world, 1, parent, 1.0f, eye, {0, 1, 0}, up, {-1, 0, 0}, sun);
    CHECK(near3(par.transform_dir({1, 0, 0}), 0, 2, 0) && near3(par.transform_dir({0, 0, 1}), 0, 0, 2));
    // #2263 (0x147390 [H]): 4 turns about local Z to the light, a low sun at +X here (the shadow cards of tall buildings).
    const assets::Mat3x4 lit = render::billboard_world(world, 4, parent, 1.0f, eye, right, up, fwd, {3, 0, 1});
    CHECK(near3(lit.transform_dir({0, -1, 0}), 2, 0, 0) && near3(lit.transform_dir({0, 0, 1}), 0, 0, 2));
    CHECK(near3(render::billboard_world(world, 5, parent, 1.0f, eye, right, up, fwd, {3, 0, 1}).transform_dir({0, -1, 0}), 0, -2, 0));
}

// ledger: verifies GameObjectType.Camera_Aligned
static void test_camera_aligned_billboards_follow_the_camera() {
    // Camera_Aligned (galactic planets, PLANETS.XML) makes retail refresh the model's transform every frame
    // (0x3989a0 -> 0x2be640 -> 0x3ac530), so a planet that does not move still turns its billboard bones to the
    // current camera. The port evaluates billboards on every draw: the same object world, drawn under two cameras,
    // faces each of them.
    assets::Mat3x4 world;
    for (int i = 0; i < 3; ++i) world.m[i][i] = 1.0f;
    const assets::Float3 up{0, 0, 1}, sun{0, 0, 1};
    const assets::Mat3x4 a = render::billboard_world(world, 2, world, 0.0f, {0, -100, 0}, {1, 0, 0}, up, {0, 1, 0}, sun);
    const assets::Mat3x4 b = render::billboard_world(world, 2, world, 0.0f, {100, 0, 0}, {0, 1, 0}, up, {-1, 0, 0}, sun);
    CHECK(near3(a.transform_dir({0, -1, 0}), 0, -1, 0));  // -Y faces the camera at -Y
    CHECK(near3(b.transform_dir({0, -1, 0}), 1, 0, 0));   // and, unmoved, the camera at +X next frame
}

namespace {
struct RunSpec {
    uint64_t ticks = 600;
    int32_t workers = -1;
    uint32_t seed = 7;
    bool snapshots = false;       // capture + publish + interpolate + instances after every tick
    bool parallel = true;         // snapshot fan-out on the session's job system (else serial_for)
    bool check_store = false;     // the primary store's digest is unchanged by every capture
    std::vector<uint64_t>* digests = nullptr;  // per-tick snapshot digests
    uint32_t* max_objects = nullptr;
    const FileProvider* anim_files = nullptr;  // R3: sim-owned animation on the session (SimSessionSpec)
    bool anim_crc = false;
    bool* anim_seen = nullptr;  // set when the session exposed an AnimWorld after a tick
};
}  // namespace

static CrcLog run(const objects::GameObjectTypes& types, const terrain::MapData& map, const sim::TypeCrcIndex& index,
                  const render::SnapshotTypeTable& table, const RunSpec& spec) {
    jobs::JobSystem js(jobs::JobSystemConfig{spec.workers});
    render::SimSessionSpec ss;
    ss.seed = spec.seed;
    ss.anim_files = spec.anim_files;
    ss.anim_crc = spec.anim_crc;
    render::SimSession s(types, js, map, index, ss);
    render::SnapshotBuffer buf;
    render::InterpolatedFrame frame;
    render::SimInstanceBuilder builder(table);
    render::GpuModel fake;
    FakeModels models;
    models.model = &fake;
    models.table = &table;
    std::vector<render::Instance> fg, bg;
    const ParallelFor pf = spec.parallel ? ParallelFor(jobs::make_parallel_for(js)) : ParallelFor(serial_for);
    for (uint64_t i = 0; i < spec.ticks && s.tick(); ++i) {
        if (!spec.snapshots) continue;
        uint64_t before = 0;
        if (spec.check_store) {
            StateHasher h;
            s.host().tactical()->primary().hash_state(h);
            before = h.digest();
        }
        auto snap = std::make_shared<render::SimSnapshot>();
        CHECK(render::capture_snapshot(s.host(), table, *snap, pf));
        if (spec.anim_seen && s.anim_world()) *spec.anim_seen = true;
        if (spec.check_store) {
            StateHasher h;
            s.host().tactical()->primary().hash_state(h);
            CHECK(h.digest() == before);
        }
        if (spec.digests) spec.digests->push_back(snap->digest());
        if (spec.max_objects) *spec.max_objects = std::max(*spec.max_objects, static_cast<uint32_t>(snap->objects.size()));
        buf.publish(std::move(snap));
        const render::SnapshotBuffer::Pair p = buf.latest();
        for (render::InterpMode m : {render::InterpMode::Original, render::InterpMode::Smooth}) {
            render::interpolate(p.prev.get(), p.curr, 0.5f, m, frame);
            builder.build(frame, models, fg, bg);
        }
    }
    return s.host().crc_log();
}

static bool same_log(const CrcLog& a, const CrcLog& b, const char* what) {
    const CrcDivergence d = first_divergence(a, b);
    std::printf("  %s: %zu vs %zu records: %s\n", what, a.records.size(), b.records.size(), d.message.c_str());
    return !d.diverged && a.records.size() == b.records.size() && !a.records.empty();
}

static void test_synthetic(const render::SyntheticSimWorld& w) {
    render::SnapshotTypeTable table;
    table.build(w.types, objects::ModeKind::Space);
    // Type table from the typed view (variant Sim_Corvette inherits the model; the marker has none).
    const objects::TypeIndex frig = w.types.resolve_name("Sim_Frigate"), corv = w.types.resolve_name("Sim_Corvette"),
                             mark = w.types.resolve_name("Sim_Marker");
    CHECK(table[frig].model == render::kSyntheticModel && table[corv].model == render::kSyntheticModel && table[mark].model.empty());
    // #1653: the environment draws its secondary sky even when the mod gives the object no SKY_DOME behavior.
    const auto nebula = w.types.resolve_name("Sim_Nebula"), planet = w.types.resolve_name("Sim_Planet");
    CHECK(table.valid(nebula) && table[nebula].model == render::kSyntheticModel);
    terrain::Environment environment;
    environment.skydome[1] = " sim_nebula ";
    const auto lighting = render::Lighting::from_environment(environment, true);
    CHECK(lighting.skydome[1] == "sim_nebula");
    table.omit_skydomes(lighting.skydome);
    CHECK(table.valid(nebula) && table[nebula].model.empty());
    CHECK(table.valid(planet) && table[planet].in_background && table[planet].model == render::kSyntheticModel);
    CHECK(table[frig].scale == 60.0f && table[corv].scale == 40.0f && table[frig].lod_bias == 4.0f && table[frig].max_health == 1200.0f);
    {   // set_owner_colours replaces owner % 9 for the owners it lists
        uint8_t idx = 0;
        table.hull_color(1, frig, idx);
        CHECK(idx == 1);
        table.set_owner_colours({5, 2});
        table.hull_color(0, frig, idx);
        CHECK(idx == 5);
        const materials::float4 c1 = table.hull_color(1, frig, idx);
        CHECK(idx == 2 && c1.x == table.palette()[2].x && c1.y == table.palette()[2].y);
        table.hull_color(4, frig, idx);
        CHECK(idx == 4);  // past the list: owner % 9
        table.set_owner_colours({40});
        table.hull_color(0, frig, idx);
        CHECK(idx == 40 % 9);
        table.set_owner_colours({});
        table.hull_color(0, frig, idx);
        CHECK(idx == 0);
        // #468: a display colour replaces the palette entry (the index stays); nullopt and later owners keep the palette
        const materials::float4 green{50 / 255.0f, 209 / 255.0f, 63 / 255.0f, 1};
        table.set_owner_display_colors({green, std::nullopt});
        const materials::float4 d0 = table.hull_color(0, frig, idx);
        CHECK(idx == 0 && d0.x == green.x && d0.y == green.y && d0.z == green.z);
        const materials::float4 d1 = table.hull_color(1, frig, idx);
        CHECK(idx == 1 && d1.x == table.palette()[1].x && d1.y == table.palette()[1].y);
        const materials::float4 d2 = table.hull_color(2, frig, idx);
        CHECK(d2.x == table.palette()[2].x);
        // #2189 (0x3935b0): in a campaign battle every owner's hull takes No_Colorization_Color, while the owner's own colour
        // (radar, icons, silhouette) and the palette index stay.
        table.set_faction_hulls(true);
        const materials::float4 h0 = table.hull_color(0, frig, idx), o0 = table.owner_color(0, frig);
        CHECK(idx == 0 && h0.x == 1.0f && h0.y == 1.0f && h0.z == 1.0f && o0.x == green.x && o0.y == green.y && o0.z == green.z);
        const materials::float4 h1 = table.hull_color(1, frig, idx), o1 = table.owner_color(1, frig);
        CHECK(idx == 1 && h1.x == 1.0f && h1.y == 1.0f && h1.z == 1.0f && o1.x == table.palette()[1].x && o1.y == table.palette()[1].y);
        table.set_faction_hulls(false);
        CHECK(table.hull_color(0, frig, idx).x == green.x);
        table.set_owner_display_colors({});
        // set_owner_factions: the neutral check reads the owner's faction, not faction[owner] (a skirmish's Neutral player
        // sits after the slots: Thrawn's Revenge's player 2 is the Neutral faction 3).
        const std::vector<uint32_t> skirmish{0, 1, 3, 4};
        CHECK(render::snapshot_owner_faction(2, skirmish) == 3 && render::snapshot_owner_faction(3, skirmish) == 4);
        CHECK(render::snapshot_owner_faction(6, skirmish) == 6 && render::snapshot_owner_faction(-1, skirmish) == -1);
        CHECK(render::snapshot_owner_faction(2, {}) == 2);
    }

    // Read-only: CRC logs with and without the render side after every tick.
    RunSpec off;
    const CrcLog a = run(w.types, w.map, *w.index, table, off);
    RunSpec on = off;
    on.snapshots = true;
    on.check_store = true;
    uint32_t max_objects = 0;
    on.max_objects = &max_objects;
    const CrcLog b = run(w.types, w.map, *w.index, table, on);
    std::printf("synthetic: 600 ticks, snapshots of up to %u drawable objects\n", max_objects);
    CHECK(same_log(a, b, "snapshots off vs on"));
    CHECK(a.records.size() == 601);
    CHECK(max_objects == 2 + 16 + 8 + 30);  // stations, frigates, corvettes, asteroids (marker / unknown not drawable)

    // R3: sim-owned animation on the session (both opt-in states of the "anim" CRC system): snapshots + reads of the
    // session's AnimWorld after every tick leave the CRC log unchanged; "anim" is registered only when opted in.
    for (bool crc : {false, true}) {
        RunSpec aoff;
        aoff.ticks = 300;
        aoff.anim_files = w.files.get();
        aoff.anim_crc = crc;
        const CrcLog c = run(w.types, w.map, *w.index, table, aoff);
        RunSpec aon = aoff;
        aon.snapshots = true;
        bool seen = false;
        aon.anim_seen = &seen;
        const CrcLog e = run(w.types, w.map, *w.index, table, aon);
        const bool has = std::find(e.systems.begin(), e.systems.end(), "anim") != e.systems.end();
        std::printf("synthetic + sim-owned animation (\"anim\" CRC %s): world %s\n", crc ? "on" : "off", seen ? "exposed" : "MISSING");
        CHECK(same_log(c, e, "snapshots off vs on"));
        CHECK(has == crc && seen);
    }

    // Thread determinism of snapshot building: per-tick digests for every worker count + serial.
    std::vector<uint64_t> ref;
    RunSpec d = on;
    d.ticks = 200;
    d.check_store = false;
    d.max_objects = nullptr;
    d.parallel = false;
    d.workers = 0;
    d.digests = &ref;
    run(w.types, w.map, *w.index, table, d);
    CHECK(ref.size() == 200);
    for (int32_t workers : jobs::determinism_worker_counts()) {
        std::vector<uint64_t> got;
        d.parallel = true;
        d.workers = workers;
        d.digests = &got;
        run(w.types, w.map, *w.index, table, d);
        CHECK(got == ref);
        std::printf("  snapshot digests workers %d: %s (last %016" PRIx64 ")\n", workers, got == ref ? "identical" : "DIFFER",
                    got.empty() ? 0 : got.back());
    }

    // Snapshot contents at tick 0 (after spawn).
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    render::SimSession s(w.types, js, w.map, *w.index);
    render::SimSnapshot snap;
    CHECK(render::capture_snapshot(s.host(), table, snap, jobs::make_parallel_for(js)));
    CHECK(snap.objects.size() == 56 && snap.store_objects == 57 && snap.tick == 0);
    bool ascending = true;
    for (size_t i = 1; i < snap.objects.size(); ++i) ascending = ascending && snap.objects[i - 1].id < snap.objects[i].id;
    CHECK(ascending);
    const render::SnapshotObject& station0 = snap.objects[0];  // first placement: side 0 station
    CHECK(station0.id == 1 && station0.owner == 0 && station0.team_index == 0 && station0.flags == render::kSnapDrawable);
    std::printf("  tick 0: object 1 type %u owner %d at (%.1f, %.1f) health %.1f (%.3f), colour (%.3f, %.3f, %.3f)\n", station0.type,
                station0.owner, static_cast<double>(station0.position.x), static_cast<double>(station0.position.y),
                static_cast<double>(station0.health), static_cast<double>(station0.health_fraction),
                static_cast<double>(station0.team_color.x), static_cast<double>(station0.team_color.y),
                static_cast<double>(station0.team_color.z));
    CHECK(station0.team_color.x == table.palette()[0].x && near(station0.position.x, -3900.0f, 0.01f) && station0.health_fraction == 1.0f);
    const render::SnapshotObject* corvette = nullptr;
    for (const auto& o : snap.objects)
        if (o.type == corv && !corvette) corvette = &o;
    CHECK(corvette && near(corvette->health_fraction, 0.75f) && corvette->team_index <= 1);
    render::SimSnapshot all;
    render::SnapshotOptions everything;
    everything.drawable_only = false;
    render::capture_snapshot(s.host(), table, all, serial_for, everything);
    CHECK(all.objects.size() == 57);
}

#ifdef ALAMO_SIM_HAVE_BATTLES
// ------------------------------------------------------------------------- #812 the one snapshot fill
// fill_snapshot from a hand-built battle (StubBattleView: no campaign, no TacticalBattle) on the synthetic map: every
// reader the view feeds without combat / ability state, and the same snapshot as the separate calls in the order the
// game's capture made them before #812 (including presentation fields).
// #1841: stealth shared a bit with the death clone, so the game took every cloaked ship for a wreck. Two flags with one value
// do not compile here (duplicate case), and neither does a flag this list leaves out (-Wswitch).
constexpr bool own_bit(render::SnapshotFlag f) {
    switch (f) {
        case render::kSnapDying:
        case render::kSnapBackground:
        case render::kSnapDrawable:
        case render::kSnapFogHidden:
        case render::kSnapCorpse:
        case render::kSnapContained:
        case render::kSnapStealthMeshes:
        case render::kSnapDeathClone: return std::has_single_bit(static_cast<uint8_t>(f));
    }
    return false;
}
static_assert([] {
    for (uint32_t bit = 1; bit < 0x100; bit <<= 1)
        if (!own_bit(static_cast<render::SnapshotFlag>(bit))) return false;
    return true;
}());

static void test_snapshot_fill(const render::SyntheticSimWorld& w) {
    render::SnapshotTypeTable table;
    table.build(w.types, objects::ModeKind::Space);
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    render::SimSession s(w.types, js, w.map, *w.index);
    render::SimSnapshot probe;
    CHECK(render::capture_snapshot(s.host(), table, probe));
    CHECK(probe.objects.size() >= 6);
    if (probe.objects.size() < 6) return;
    objects::ObjectId id[6];
    for (size_t k = 0; k < 6; ++k) id[k] = probe.objects[k].id;
    const objects::TypeIndex drawable = probe.objects[0].type;

    test::StubBattleView v;
    v.frame_value = 50;
    v.effects = {{id[0], "SMOKE_A", 75, 40}, {id[1], "", 50, 41}, {999999, "GONE", 75, 42}};  // empty / absent: dropped
    v.space = true;
    v.unit(id[1]).holder = id[0];
    v.unit(id[2]).has_attitude = true;
    v.unit(id[2]).roll = 0.25f;
    v.unit(id[2]).pitch = -0.5f;
    v.unit(id[3]).movable = true;
    v.unit(id[3]).movement.speed = 5.0f;
    v.unit(id[3]).movement.max_speed = 10.0f;
    v.unit(id[3]).engines_online = 0;  // off, timed until frame 80
    v.unit(id[3]).engine_reenable = 80;
    v.locomotors[static_cast<uint32_t>(probe.objects[3].type)] = "SIMPLE_SPACE_LOCOMOTOR";
    v.unit(id[4]).fog_hidden = true;
    const std::vector<uint8_t> fog_state = {0, 1, 2, 3}, fog_fade = {255, 255, 0, 0};
    v.fog_on = true;
    v.fog_view.valid = true;
    v.fog_view.player = 0;
    v.fog_view.width = v.fog_view.height = 2;
    v.fog_view.cell_w = v.fog_view.cell_h = 100.0f;
    v.fog_view.state = fog_state;
    v.fog_view.fade = fog_fade;
    v.reinforce_on = true;
    v.reinforce_cells = {1, 0, 1, 0};

    render::SimSnapshot prev;  // id[0] had unit ability 3 active: Deactivated now
    prev.objects = {probe.objects[0]};
    prev.objects[0].ability_bits[0] = uint64_t{1} << 3;
    const objects::ObjectId corpse_id = 100000;
    std::vector<render::SnapshotEffect> host_fx(1), lua_fx(2);
    host_fx[0] = {id[2], "LOB", 239, 50};
    lua_fx[0] = {id[0], "LUA_FX", render::kEffectLua, 50};
    lua_fx[0].lua_seq = 1;
    lua_fx[1] = {corpse_id, "LUA_ON_CORPSE", render::kEffectLua, 50};  // the corpse comes after the Lua effects: dropped
    lua_fx[1].lua_seq = 2;
    render::SnapshotCorpse corpse;
    corpse.id = corpse_id;
    corpse.type = drawable;
    corpse.alpha = 0.5f;
    corpse.roll = 0.7f;
    v.unit(corpse_id).has_attitude = true;
    v.unit(corpse_id).pitch = 1.0f;
    v.unit(id[5]).has_attitude = true;
    v.unit(id[5]).roll = std::nanf("");
    v.unit(id[5]).pitch = 0.1f;

    // #335: placement tilt reaches live objects. The mini 0x2B ALT never replaces the health ALT.
    v.poses[id[0]] = {0.25f, -0.5f, 2, 100.0f};
    v.poses[corpse_id] = {0.1f, 0.2f, 1, 100.0f};
    v.poses[id[4]] = {0.0f, 0.0f, 3, 100.0f};

    // The two stations share a type. Only the first combat list matches its three hardpoints.
    std::vector<objects::ObjectId> stations;
    for (const auto& o : probe.objects)
        if (o.hardpoint_count == 3) stations.push_back(o.id);
    CHECK(stations.size() == 2);
    if (stations.size() != 2) return;
    for (size_t i = 0; i < stations.size(); ++i) {
        auto& unit = v.unit(stations[i]);
        unit.combat = true;
        unit.hardpoints.resize(3 + i);
        unit.hardpoints[1].destroyed = true;
    }
    const std::vector<render::SnapshotCorpse> corpses = {corpse};
    const std::vector<render::SnapshotMuzzle> muzzles = {{id[0], "MuzzleA_00", -1, -1}};
    const std::vector<render::SnapshotFootPlant> plants = {{id[1], 1, {1, 2, 3}, "FP"}};

    render::SnapshotFill in;
    in.table = &table;
    in.prev = &prev;
    in.local_player = 0;
    in.fog_reinforce = true;
    in.script_hidden = [&id](objects::ObjectId o) { return o == id[5]; };
    in.host_effects = host_fx;
    in.lua_effects = lua_fx;
    in.corpses = corpses;
    in.muzzles = muzzles;
    in.foot_plants = plants;
    render::AbilityFxTracker fx_a, fx_b;
    in.ability_fx = &fx_a;
    render::SimSnapshot snap;
    CHECK(render::fill_snapshot(s.host(), &v, in, snap));
    const render::SnapshotObject* o0 = snap.find(id[0]);
    const render::SnapshotObject *o1 = snap.find(id[1]), *o2 = snap.find(id[2]), *o3 = snap.find(id[3]), *o4 = snap.find(id[4]),
                                 *o5 = snap.find(id[5]), *oc = snap.find(corpse_id);
    CHECK(o0 && o1 && o2 && o3 && o4 && o5 && oc);
    if (!(o0 && o1 && o2 && o3 && o4 && o5 && oc)) return;
    CHECK(snap.effects.size() == 3 && snap.effects[0].asset == "SMOKE_A" && snap.effects[1].asset == "LUA_FX" &&
          snap.effects[1].lua_seq == 1 && snap.effects[2].asset == "LOB");  // ascending id, report order per id
    CHECK((o1->flags & render::kSnapContained) != 0 && (o0->flags & render::kSnapContained) == 0);
    CHECK(o5->script_hidden && !o0->script_hidden);
    CHECK(o5->roll == 0.0f && o5->pitch == 0.1f);
    CHECK(oc->roll == 0.7f && oc->pitch == 0.0f && oc->tilt_x == 0.0f && oc->tilt_y == 0.0f);
    CHECK(o0->tilt_x == 0.25f && o0->tilt_y == -0.5f && o0->alt == 0);
    CHECK(o1->tilt_x == 0.0f && o1->alt == 0 && o4->tilt_y == 0.0f && o4->alt == 0);
    CHECK((snap.hardpoint_destroyed == std::vector<uint8_t>{0, 1, 0, 0, 0, 0}));
    CHECK((o4->flags & render::kSnapFogHidden) != 0 && (o3->flags & render::kSnapFogHidden) == 0);
    CHECK(snap.fog && snap.fog->width == 2 && snap.fog->state.size() == 4 && snap.fog->reinforce.size() == 4 && snap.fog->reinforce[2] == 1);
    CHECK(o2->roll == 0.25f && o2->pitch == -0.5f && o1->roll == 0.0f);
    CHECK(o3->engine_flags == (render::kEngineGlowUnit | render::kEngineGlowOff) && o3->engine_timer_frames == 30 &&
          o3->engine_speed_ratio == 0.5f && o2->engine_flags == 0);
    CHECK((oc->flags & render::kSnapCorpse) != 0 && oc->fade == 0.5f);
    CHECK(snap.muzzles.size() == 1 && snap.foot_plants.size() == 1 && snap.foot_plants[0].foot == 1);
    CHECK(snap.ability_events.size() == 1 && snap.ability_events[0].id == id[0] && snap.ability_events[0].type == 3 &&
          snap.ability_events[0].kind == render::SnapshotAbilityKind::Deactivated);
    CHECK(snap.projectiles.empty() && snap.beams.empty() && snap.jamming.jammers.empty() && snap.hardpoint_events.empty());

    // The separate calls in the order BattleView::capture made them before #812.
    render::SimSnapshot ref;
    CHECK(render::capture_snapshot(s.host(), table, ref));
    render::apply_battle_state(v, ref, &table, nullptr);
    render::apply_battle_projectiles(v, ref, table);
    render::apply_battle_zaps(v, ref, &prev, nullptr);
    render::apply_battle_jamming(v, 0, ref, &table);
    render::append_snapshot_effects(ref, host_fx);
    render::apply_contained(ref, [&v](const render::SnapshotObject& o) { return v.contained_by(o.id) != objects::kNoObjectId; });
    render::apply_script_hidden(ref, [&id](const render::SnapshotObject& o) { return o.id == id[5]; });
    render::apply_battle_fog(v, 0, ref);
    render::apply_battle_fog_reinforce(v, 0, ref);
    render::append_snapshot_effects(ref, lua_fx);
    render::add_snapshot_corpses(ref, table, corpses);
    render::set_snapshot_muzzles(ref, muzzles);
    render::set_snapshot_foot_plants(ref, plants);
    render::apply_battle_ability_fx(v, fx_b, {}, nullptr, ref, &table);
    render::set_snapshot_ability_events(ref, &prev);
    CHECK(snap.digest() == ref.digest());
    std::printf("  snapshot fill: digest %016" PRIx64 " (separate calls %016" PRIx64 ")\n", snap.digest(), ref.digest());

    {  // #1579 the fill sees values without live combat or ability systems.
        auto& source = v.looks[id[0]];
        source.bribed = source.stealth_applied = true;
        source.ability_bits[0] = 1ull << render::kAbilityStealth;
        v.looks[id[1]].stealth_broken = true;
        v.units[id[1]].container = id[0];  // #2264
        v.marked = {id[1]};
        v.beam_sources[id[0]].push_back({render::kBeamTractor, 42, id[1]});
        v.beam_sources[id[1]].push_back({render::kBeamLaserZap, 43});
        tactical::abilities::AbilityEvent zap{};
        zap.kind = tactical::abilities::AbilityEventKind::Zap;
        zap.id = id[1];
        zap.point = {2, 3, 4};
        v.ability_log.push_back(zap);
        v.jammers[id[0]] = {.jammed = true, .radius = 22.0f, .special = &v.specials.emplace_back()};
        render::SimSnapshot visual;
        CHECK(render::fill_snapshot(s.host(), &v, in, visual));
        const auto* hidden = visual.find(id[0]);
        const auto* broken = visual.find(id[1]);
        CHECK(hidden && hidden->bribed && hidden->ability_active(render::kAbilityStealth) && (hidden->flags & render::kSnapStealthMeshes) &&
              (hidden->flags & render::kSnapDeathClone) == 0);  // #1841: a cloaked ship is not a wreck
        CHECK(broken && broken->stealth_time > 0 && broken->weakness_marked);
        CHECK(hidden->squad == objects::kNoObjectId && broken->squad == id[0]);
        CHECK(visual.beams.size() == 2 && visual.beams[0].target == id[1] && visual.beams[1].fixed_end && visual.beams[1].end.z == 4);
        CHECK(visual.jamming.jammed.size() == 1 && visual.jamming.jammers.size() == 1 && visual.jamming.jammers[0].radius == 22.0f);
        // After the host clears the event, infer the same zap from a vanished enemy projectile.
        v.ability_log.pop_back();
        v.zap_sources[id[1]] = 43;
        v.enemies.emplace_back(o1->owner, 7);
        render::BeamStyleTable styles;
        auto style = render::default_beam_style(render::kBeamLaserZap, {});
        style.radius = 10.0f;
        styles.add(43, style);
        in.beam_styles = &styles;
        prev.projectiles.push_back({.owner = 7, .position = o1->position, .speed = 3.0f});
        render::SimSnapshot inferred;
        CHECK(render::fill_snapshot(s.host(), &v, in, inferred));
        CHECK(inferred.beams.size() == 2 && inferred.beams[1].kind == render::kBeamLaserZap &&
              inferred.beams[1].owner == id[1] && inferred.beams[1].end.x == o1->position.x + 3.0f);
        prev.projectiles.pop_back();
        in.beam_styles = nullptr;
        v.enemies.pop_back();
        v.zap_sources.clear();
        v.looks.clear();
        v.units[id[1]].container = objects::kNoObjectId;
        v.marked.clear();
        v.beam_sources.clear();
        v.ability_log.clear();
        v.jammers.clear();
        v.specials.clear();
    }

    {  // #1841, 0x53ddc0: without fog an enemy's cloaked ship is still not drawn, an own one is.
        const int32_t owner = o1->owner, enemy = owner + 1;
        v.fog_on = false;
        v.unit(id[1]).stealthed = true;
        v.enemies.emplace_back(owner, enemy);
        for (const int32_t player : {owner, enemy}) {
            in.local_player = player;
            render::SimSnapshot clear;
            CHECK(render::fill_snapshot(s.host(), &v, in, clear) && !clear.fog);
            const render::SnapshotObject* cloaked = clear.find(id[1]);
            CHECK(cloaked && ((cloaked->flags & render::kSnapFogHidden) != 0) == (player == enemy));
        }
        in.local_player = 0;
        v.enemies.pop_back();
        v.unit(id[1]).stealthed = false;
        v.fog_on = true;
    }

    {  // The next battle's tables can get a freed battle's address and size: the types follow the names, not the address.
        std::vector<tactical::combat::ProjectileDesc>& descs = v.combat_tables.projectiles;
        descs.resize(1);
        descs[0].name = std::string(w.types.name(drawable));
        v.projectiles.resize(1);
        render::SimSnapshot first, next;
        render::apply_battle_projectiles(v, first, table);
        CHECK(first.projectiles.size() == 1 && first.projectiles[0].type == drawable);
        descs[0].name = "No_Such_Projectile";
        render::apply_battle_projectiles(v, next, table);
        CHECK(next.projectiles.size() == 1 && next.projectiles[0].type == objects::kNone);
        descs.clear();
        v.projectiles.clear();
    }

    // No battle: the store, the corpses / muzzles / foot plants and the ability events only.
    render::SimSnapshot bare = snap;
    bare.jamming.jammed.push_back(id[1]);
    bare.jamming.jammers.emplace_back();
    bare.jamming.stealthed.push_back(id[2]);
    bare.jamming.heal_blobs.emplace_back();
    CHECK(render::fill_snapshot(s.host(), nullptr, in, bare));
    CHECK(bare.jamming.jammed.empty() && bare.jamming.jammers.empty() && bare.jamming.stealthed.empty() &&
          bare.jamming.heal_blobs.empty());
    const render::SnapshotObject* b1 = bare.find(id[1]);
    CHECK(bare.effects.empty() && !bare.fog && b1 && (b1->flags & render::kSnapContained) == 0 && bare.find(corpse_id) &&
          bare.muzzles.size() == 1 && bare.ability_events.size() == 1);
}
#endif

// --------------------------------------------------------------------------------- instance builder
static void test_instances(const render::SyntheticSimWorld& w) {
    render::SnapshotTypeTable table;
    table.build(w.types, objects::ModeKind::Space);
    render::GpuModel box;
    box.asset = render::debug_box_model("BOX");
    box.uid = 12345;
    FakeModels models;
    models.model = &box;
    models.table = &table;
    const objects::TypeIndex frig = w.types.resolve_name("Sim_Frigate"), mark = w.types.resolve_name("Sim_Marker");
    render::InterpolatedFrame f;
    render::SnapshotObject a;
    a.id = 5;
    a.type = frig;
    a.position = {100, 200, 3};
    a.facing = {0, 1, 0};
    a.lod_bias = 2.5f;
    a.fade = 0.5f;
    a.team_color = {0.25f, 0.5f, 0.75f, 1};
    a.hardpoint_count = 2;
    a.hardpoint_first = 0;
    render::SnapshotObject bgo = a;
    bgo.id = 6;
    bgo.flags = render::kSnapBackground;
    bgo.fade = 1.0f;
    bgo.hardpoint_count = 0;
    render::SnapshotObject faded = a;
    faded.id = 7;
    faded.fade = 0.0f;
    faded.hardpoint_count = 0;
    render::SnapshotObject none = a;
    none.id = 8;
    none.type = mark;
    none.hardpoint_count = 0;
    auto captured = std::make_shared<render::SimSnapshot>();
    f.held = captured;
    f.objects = {a, bgo, faded, none};
    captured->hardpoint_destroyed = {0, 1};
    render::SimInstanceBuilder builder(table);
    std::vector<render::Instance> fg, bg;
    render::SimInstanceStats st;
    builder.build(f, models, fg, bg, &st);
    CHECK(fg.size() == 1 && bg.size() == 1 && st.objects == 4 && st.drawn == 2 && st.background == 1 && st.faded_out == 1 &&
          st.no_model == 1 && st.hardpoints_destroyed == 1);
    if (fg.size() == 1) {
        const render::Instance& in = fg[0];
        const assets::Mat3x4 t = render::object_transform(a.position, a.facing, 60.0f);
        CHECK(std::memcmp(&in.transform, &t, sizeof t) == 0);
        CHECK(near(in.transform.m[0][0], -60.0f) && near(in.transform.m[1][1], -60.0f) && in.transform.m[0][3] == 100.0f);  // nose (-Y) along +Y
        CHECK(in.model == &box && in.light_scale.w == 0.5f && in.team_color_override && in.team_color.z == 0.75f && in.lod_bias == 2.5f);
        CHECK(in.mesh_hidden.size() == box.asset->meshes.size() + 2);  // fallback layout: meshes + hardpoint slots
    }
    const render::HardpointVisibility* hv = builder.hardpoint_state(5);
    CHECK(hv && hv->destroyed(1) && !hv->destroyed(0));
    // Sticky: the destroyed bit stays when a later frame no longer reports it; objects leaving the frame drop state.
    captured->hardpoint_destroyed = {0, 0};
    f.objects = {a};
    builder.build(f, models, fg, bg, &st);
    hv = builder.hardpoint_state(5);
    CHECK(hv && hv->destroyed(1) && st.hardpoints_destroyed == 1);
    CHECK(builder.tracked_objects() == 1 && !builder.hardpoint_state(6));
    // Camera interface: parameters in, the same matrices as the orbit camera out.
    render::OrbitCamera cam;
    cam.target = {1, 2, 3};
    cam.yaw = 0.3f;
    cam.pitch = 0.9f;
    cam.distance = 500.0f;
    const render::CameraParams cp = render::camera_params(cam, 10.0f, 7000.0f);
    const render::ViewMatrices v0 = render::make_view(cam, 640, 480, 10.0f, 7000.0f), v1 = render::camera_view(cp, 640, 480);
    CHECK(std::memcmp(&v0.view_proj, &v1.view_proj, sizeof v0.view_proj) == 0 && v0.eye.x == v1.eye.x);
}

// ------------------------------------------------------------------------------------------- GPU
namespace {
struct Gpu : render::test::GpuCore {
    render::Renderer renderer;
};

using Offscreen = render::test::OffscreenWithDepth;  // alamo/render/offscreen.hpp

// #2198: the debug labels of one Renderer::render, per command buffer. The calls still reach the driver.
class LabelLog {
public:
    explicit LabelLog(const rhi::Context& ctx) : fn_(const_cast<rhi::InstanceFns&>(ctx.vki())), saved_(fn_) {
        log_ = this;
        if (!saved_.vkCmdBeginDebugUtilsLabelEXT) return;
        fn_.vkCmdBeginDebugUtilsLabelEXT = [](VkCommandBuffer cmd, const VkDebugUtilsLabelEXT* label) {
            {
                std::lock_guard lock(log_->mutex_);
                Buffer& b = log_->buffers_[cmd];
                b.names.insert(label->pLabelName);
                ++b.open;
            }
            log_->saved_.vkCmdBeginDebugUtilsLabelEXT(cmd, label);
        };
        fn_.vkCmdEndDebugUtilsLabelEXT = [](VkCommandBuffer cmd) {
            {
                std::lock_guard lock(log_->mutex_);
                CHECK(--log_->buffers_[cmd].open >= 0);
            }
            log_->saved_.vkCmdEndDebugUtilsLabelEXT(cmd);
        };
    }
    ~LabelLog() {
        // Only these two: pipeline jobs may be reading the rest of the table.
        fn_.vkCmdBeginDebugUtilsLabelEXT = saved_.vkCmdBeginDebugUtilsLabelEXT;
        fn_.vkCmdEndDebugUtilsLabelEXT = saved_.vkCmdEndDebugUtilsLabelEXT;
        log_ = nullptr;
    }
    LabelLog(const LabelLog&) = delete;
    LabelLog& operator=(const LabelLog&) = delete;

    // Every label closed; each secondary labelled with the pass it was recorded for.
    void check(VkCommandBuffer primary, uint32_t secondaries) const {
        if (!saved_.vkCmdBeginDebugUtilsLabelEXT) return;
        CHECK(buffers_.size() == secondaries + 1u && buffers_.contains(primary));
        for (const auto& [cmd, b] : buffers_) {
            CHECK(b.open == 0);
            if (cmd != primary) CHECK(b.names == std::set<std::string>{"scene.opaque"});
        }
    }

private:
    struct Buffer {
        std::set<std::string> names;
        int open = 0;
    };
    static inline LabelLog* log_ = nullptr;
    rhi::InstanceFns& fn_;
    const rhi::InstanceFns saved_;
    std::mutex mutex_;
    std::map<VkCommandBuffer, Buffer> buffers_;
};
}  // namespace

static bool render_frame(Gpu& g, Offscreen& o, const render::ViewMatrices& vm, std::span<const render::Instance> inst,
                         render::GpuModel& resident, render::DrawStats& stats, uint32_t threads = 2) {
    rhi::Frame* f = g.ring.begin_frame();
    if (!f) return false;
    VkCommandBuffer cmd = f->cmd();
    const rhi::DeviceFns& fn = g.ctx.vkd();
    const rhi::AcquireResult acq = g.up.record_acquires(cmd);
    g.renderer.make_resident(resident);
    render::PassTarget pt;
    pt.color = o.color.handle;
    pt.color_view = o.color.view;
    pt.depth = o.depth.handle;
    pt.depth_view = o.depth.view;
    pt.extent = {o.w, o.h};
    pt.clear[0] = 0.0f;
    pt.clear[1] = 0.0f;
    pt.clear[2] = 0.25f;
    pt.clear[3] = 1.0f;
    pt.color_after = rhi::ImageState::TransferSrc;
    render::RecordOptions ro;
    ro.threads = threads;
    // The 56 boxes otherwise collapse into one instanced draw below the chunk threshold.
    ro.instancing = false;
    ro.min_draws_per_chunk = 1;
    ro.post = false;
    ro.shadows = false;
    render::DrawTiming timing;
    bool drawn = false;
    {
        const LabelLog labels(g.ctx);
        drawn = g.renderer.render(*f, cmd, pt, vm, inst, render::DrawMode::Unlit, ro, &stats, &timing);
        labels.check(cmd, timing.chunks);
    }
    CHECK(threads == 1 ? timing.chunks == 0 : timing.chunks >= 2);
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

// The 144 quads span three palette jobs at 64 groups per chunk.
static void test_skin_palettes(Gpu& g, Offscreen& o) {
    auto model = std::make_shared<assets::ModelAsset>();
    model->name = "SKIN_GRID";
    auto& sk = model->skeleton;
    sk.names = {"ROOT"};
    sk.parents = {-1};
    sk.visible = {1};
    sk.billboard_mode = {0};
    sk.bind_local = {assets::Mat3x4{}};
    sk.finalize();
    const uint8_t yellow[] = {255, 255, 0, 255};
    test_render_t::add_quad(*model, "SKIN", 0, -0.045f, 0.045f, -0.045f, 0.045f, 0, yellow, nullptr, false, -1, false, true);
    model->bounds = model->submeshes.front().bounds;
    model->sphere = {{0, 0, 0}, 0.1f};
    render::GpuModel quad;
    const bool uploaded = g.renderer.upload_model(model, test_render_t::synthetic_texture, quad);
    CHECK(uploaded);
    if (!uploaded) return;
    for (const auto& ticket : quad.buffer_tickets) CHECK(g.up.wait(ticket));
    render::OrbitCamera cam;
    cam.yaw = -1.5707963f;
    cam.pitch = 0;
    cam.distance = 5;
    cam.radius = 2;
    cam.fov_x = 2.0f * std::atan(0.2f);  // x and z in [-1, 1]
    const auto vm = render::make_view(cam, o.w, o.h);
    std::array<assets::Mat3x4, 12 * 12> poses{};
    std::vector<render::Instance> grid(poses.size());
    for (size_t i = 0; i < grid.size(); ++i) {
        grid[i].model = &quad;
        grid[i].transform.m[0][3] = 0.16f * (static_cast<float>(i % 12) - 5.5f);
        grid[i].transform.m[2][3] = 0.16f * (static_cast<float>(i / 12) - 5.5f);
        poses[i].m[2][3] = (i % 2) ? 0.025f : -0.025f;
        grid[i].bone_world = {&poses[i], 1};
    }
    render::DrawStats parallel, serial;
    // Keep a second slot-zero caller inside nested work throughout palette fill and recording.
    jobs::JobSystem simulation(jobs::JobSystemConfig{1, false, false});
    std::latch active(1), drawn(1);
    bool intact = false;
    std::thread owner([&] {
        jobs::ScratchScope scope;
        auto* marker = scope.arena().alloc_array<uint32_t>(1);
        *marker = 81;
        jobs::JobCounter outer;
        simulation.spawn(outer, [&] {
            jobs::JobCounter inner;
            simulation.spawn(inner, [&] {
                active.count_down();
                drawn.wait();
            });
            simulation.wait(inner);
        });
        simulation.wait(outer);
        intact = simulation.current_slot() == 0 && *marker == 81;
    });
    active.wait();
    CHECK(render_frame(g, o, vm, grid, quad, parallel));
    drawn.count_down();
    owner.join();
    CHECK(intact);
    CHECK(parallel.skinned_draws == grid.size());
    // Bottom row at 512x512. Each sample is inside its posed quad and outside the bind pose.
    CHECK(test_render_t::rgb_close(o.px(31, 496), 255, 255, 0));
    CHECK(test_render_t::rgb_close(o.px(72, 467), 255, 255, 0));
    const auto* px = static_cast<const uint8_t*>(o.readback.mapped());
    const std::vector<uint8_t> rgba(px, px + static_cast<size_t>(o.w) * o.h * 4);
    CHECK(render_frame(g, o, vm, grid, quad, serial, 1));
    CHECK(serial.skinned_draws == grid.size());
    CHECK(std::memcmp(o.readback.mapped(), rgba.data(), rgba.size()) == 0);
    g.renderer.destroy_model(quad);
}

static void test_gpu(const render::SyntheticSimWorld& w, const std::string& src_dir) {
    const bool strict = render::setup_validation_env(src_dir);
    {
        rhi::Loader probe;
        if (!probe.open()) {
            std::printf("SKIP gpu: no Vulkan loader\n");
            return;
        }
    }
    Gpu g;
    rhi::ContextDesc cd;
    cd.app_name = "alamo_render_sim_tests";
    cd.validation = strict ? rhi::Validation::Required : rhi::Validation::IfAvailable;
    if (!g.ctx.init(cd)) {
        CHECK(!strict);  // validation layer present but the device / layer failed
        std::printf("SKIP gpu: no suitable Vulkan 1.3 device\n");
        return;
    }
    std::printf("gpu: %s, validation %s%s\n", g.ctx.caps().name.c_str(), g.ctx.validation_enabled() ? "on" : "off",
                strict ? " (required)" : "");
    rhi::FrameRingDesc fd;
    fd.frames_in_flight = 2;
    fd.uniform_bytes = 16ull << 20;
    jobs::JobSystemConfig work{2};
    work.inline_small = false;
    work.background_workers = 1;
    jobs::JobSystem render_jobs(work);
    fd.recording_threads = render_jobs.slot_count();
    const bool ready = g.alloc.init(g.ctx) && g.up.init(g.ctx, g.alloc) && g.ring.init(g.ctx, g.alloc, fd);
    CHECK(ready);
    if (!ready) return;
    // The caller and each renderer worker own a different command pool, even on E-cores.
    if (auto* frame = g.ring.begin_frame()) {
        std::atomic<bool> valid{true};
        const auto record = [&](uint32_t slot) {
            if (frame->writer(slot) != std::this_thread::get_id()) valid = false;
            std::printf("render slot %u acquired by %zu\n", slot, std::hash<std::thread::id>{}(frame->writer(slot)));
            auto inheritance = rhi::vk_struct<VkCommandBufferInheritanceRenderingInfo>(
                VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO);
            inheritance.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            const auto cmd = frame->secondary(slot, inheritance);
            if (!cmd || g.ctx.vkd().vkEndCommandBuffer(cmd) != VK_SUCCESS) valid = false;
        };
        // Occupy both foreground workers before submitting the background job.
        // The caller must not help until every slot has an outstanding writer.
        std::latch foreground(render_jobs.worker_count()), background(1), start(1);
        const auto worker = [&](std::latch& acquired) {
            const uint32_t slot = render_jobs.current_slot();
            try {
                auto lease = frame->claim_writer(slot);
                acquired.count_down();
                start.wait();
                record(slot);
            } catch (const std::logic_error&) {
                valid = false;
                if (!start.try_wait()) acquired.count_down();
            }
        };
        jobs::JobCounter pending;
        {
            auto lease = frame->claim_writer(0);
            for (uint32_t i = 0; i < render_jobs.worker_count(); ++i)
                render_jobs.spawn(pending, [&] { worker(foreground); });
            foreground.wait();
            render_jobs.spawn(pending, [&] { worker(background); }, jobs::Priority::Background);
            background.wait();
            for (uint32_t slot = 1; slot < fd.recording_threads; ++slot)
                CHECK(frame->writer(slot) != std::thread::id{} && frame->writer(slot) != std::this_thread::get_id());
            bool refused = false;
            try {
                auto collision = frame->claim_writer(render_jobs.thread_count());
            } catch (const std::logic_error&) {
                refused = true;
            }
            CHECK(refused);
            start.count_down();
            record(0);
        }
        render_jobs.wait(pending);
        CHECK(valid);
        for (uint32_t slot = 0; slot < fd.recording_threads; ++slot) {
            CHECK(frame->writer(slot) == std::thread::id{});
            std::printf("render slot %u released\n", slot);
        }
        CHECK(g.ring.end_frame(*frame, {}));
    } else CHECK(false);
    render::RendererDesc rd;
    rd.js = &render_jobs;
    rd.color_format = VK_FORMAT_R8G8B8A8_UNORM;
    rd.depth_format = VK_FORMAT_D32_SFLOAT;
    const bool rinit = g.renderer.init(g.ctx, g.alloc, g.up, rd);
    CHECK(rinit);
    g.renderer.set_frame_ring(&g.ring);
    Offscreen o;
    CHECK(o.create(g, 512, 512));
    render::GpuModel box;
    std::string err;
    const bool up = rinit && g.renderer.upload_model(render::debug_box_model(render::kSyntheticModel),
                                                     [](std::string_view, assets::TextureRole) {
                                                         return std::shared_ptr<const assets::TextureAsset>();
                                                     },
                                                     box, nullptr, &err);
    CHECK(up);
    if (rinit && up) {
        render::SnapshotTypeTable table;
        table.build(w.types, objects::ModeKind::Space);
        FakeModels models;
        models.model = &box;
        models.table = &table;
        // Headless reference run, then the same sim with a snapshot + 2 rendered frames (smooth, alpha 0 / 0.5) per tick.
        RunSpec off;
        off.ticks = 90;
        const CrcLog ref = run(w.types, w.map, *w.index, table, off);
        jobs::JobSystem js(jobs::JobSystemConfig{-1});
        render::SimSessionSpec ss;
        ss.seed = off.seed;
        render::SimSession s(w.types, js, w.map, *w.index, ss);
        render::SnapshotBuffer buf;
        render::InterpolatedFrame frame;
        render::SimInstanceBuilder builder(table);
        std::vector<render::Instance> fg, bg;
        render::OrbitCamera cam;
        cam.target = {0, 0, 0};
        cam.yaw = -1.5707963f;
        cam.pitch = 1.0f;
        cam.distance = 9000.0f;
        cam.fov_x = render::tactical_fov_x(55.0f, 1.0f);
        const render::ViewMatrices vm = render::camera_view(render::camera_params(cam, 10.0f, 50000.0f), o.w, o.h);
        render::DrawStats st;
        uint32_t frames = 0;
        bool all_drawn = true;
        for (uint64_t t = 0; t < off.ticks && s.tick(); ++t) {
            auto snap = std::make_shared<render::SimSnapshot>();
            render::capture_snapshot(s.host(), table, *snap, jobs::make_parallel_for(js));
            buf.publish(std::move(snap));
            const render::SnapshotBuffer::Pair p = buf.latest();
            for (float alpha : {0.0f, 0.5f}) {
                render::interpolate(p.prev.get(), p.curr, alpha, render::InterpMode::Smooth, frame);
                builder.build(frame, models, fg, bg);
                all_drawn = render_frame(g, o, vm, fg, box, st) && all_drawn;
                ++frames;
            }
        }
        CHECK(all_drawn && frames == 180);
        CHECK(same_log(ref, s.host().crc_log(), "rendering off vs on (90 ticks, 180 frames)"));
        // Last frame: the boxes are drawn (pixels differ from the clear colour), PNG for inspection.
        const auto* px = static_cast<const uint8_t*>(o.readback.mapped());
        uint32_t lit = 0;
        for (size_t i = 0; i < static_cast<size_t>(o.w) * o.h; ++i)
            if (px[i * 4 + 0] > 40 || px[i * 4 + 1] > 40) ++lit;
        std::printf("gpu: synthetic sim frame: %u instances, %u draws, %u object pixels\n", st.instances, st.draws, lit);
        CHECK(fg.size() == 56 && st.draws >= 1 && lit > 200);
        const std::vector<uint8_t> rgba(px, px + static_cast<size_t>(o.w) * o.h * 4);
        render::DrawStats serial;
        CHECK(render_frame(g, o, vm, fg, box, serial, 1));
        CHECK(serial.instances == st.instances && serial.draws == st.draws);
        CHECK(std::memcmp(o.readback.mapped(), rgba.data(), rgba.size()) == 0);
        const std::string png = ::alamo::test::artifact_dir() + "/render_sim_synthetic.png";
        CHECK(render::write_png_rgba(png, o.w, o.h, rgba));
        std::printf("wrote %s\n", png.c_str());
        test_skin_palettes(g, o);

        // #1906 / #1909 (04a / 10s Check 2): publish a coherent PublishedSnapshot + PublishedAppearance from a live
        // SimSession, destroy the SimSession + JobSystem completely, draw with live Vulkan renderer resources from
        // the held publication, verify identical pixels, then retire GPU resources only after in-flight frames finish.
        render::SnapshotExchange::Pair held_gpu;
        {
            auto pub_table = std::make_shared<render::SnapshotTypeTable>(table);
            render::SnapshotExchange ex;
            {
                jobs::JobSystem cap_js(jobs::JobSystemConfig{2});
                render::SimSessionSpec cap_ss;
                cap_ss.seed = off.seed;
                render::SimSession cap_s(w.types, cap_js, w.map, *w.index, cap_ss);
                for (uint64_t t = 0; t < off.ticks && cap_s.tick(); ++t) {
                    if (t + 2 >= off.ticks) {
                        auto pub_snap = std::make_shared<render::SimSnapshot>();
                        CHECK(render::capture_snapshot(cap_s.host(), *pub_table, *pub_snap, jobs::make_parallel_for(cap_js)));
                        render::PublishedSnapshot pub;
                        pub.snapshot = pub_snap;
                        pub.table = pub_table;
                        pub.appearance = std::make_shared<render::PublishedAppearance>();
                        pub.timing.generation = 1;
                        pub.timing.tick = pub_snap->tick;
                        pub.timing.discontinuity = (t + 2 == off.ticks);
                        ex.publish(std::move(pub));
                    }
                }
            }
            // SimSession + JobSystem destroyed before acquiring & drawing from held_gpu!
            held_gpu = ex.acquire();
        }
        CHECK(held_gpu.prev && held_gpu.curr && held_gpu.curr->snapshot && held_gpu.curr->table && held_gpu.curr->appearance);
        render::InterpolatedFrame post_frame;
        render::interpolate(held_gpu.prev->snapshot.get(), held_gpu.curr->snapshot, 0.5f, render::InterpMode::Smooth, post_frame);
        render::SimInstanceBuilder post_builder(*held_gpu.curr->table);
        std::vector<render::Instance> post_fg, post_bg;
        post_builder.build(post_frame, models, post_fg, post_bg);
        render::DrawStats post_st;
        CHECK(render_frame(g, o, vm, post_fg, box, post_st, 1));
        CHECK(post_fg.size() == fg.size() && post_st.draws == st.draws && post_st.instances == st.instances);
        CHECK(std::memcmp(o.readback.mapped(), rgba.data(), rgba.size()) == 0);
    }
    g.ring.wait_idle();
    if (up) g.renderer.destroy_model(box);
    o.destroy(g);
    g.renderer.shutdown();
    g.ring.shutdown();
    g.up.shutdown();
    g.alloc.shutdown();
    CHECK(rhi::report_shutdown(g.ctx).clean());
}

// ------------------------------------------------------------------------------------- real data
static void test_real_data() {
    const std::string root = env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) {
        std::printf("real data: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    objects::ObjectTypeDatabase db;
    CHECK(db.load(*files));
    objects::GameObjectTypes types;
    CHECK(types.build(db, files.get()));
    const sim::TypeCrcIndex index(types);
    data::GameDatabase gdb;
    CHECK(gdb.load(*files));
    render::GameTypeResolver resolver(gdb);
    CHECK(resolver.load_render_xml(*files));
    for (const char* name : {"_SPACE_PLANET_CORELLIA_PIRACY", "_LAND_PLANET_BYSS_KIDNAPPING"}) {
        terrain::MapData map;
        CHECK(terrain::load_map(*files, name, map, &err));
        render::SnapshotTypeTable table;
        table.build(types, map.is_space() ? objects::ModeKind::Space : objects::ModeKind::Land, &resolver);
        RunSpec off;
        off.workers = 4;
        const CrcLog a = run(types, map, index, table, off);
        RunSpec on = off;
        on.snapshots = true;
        on.check_store = true;
        uint32_t max_objects = 0;
        on.max_objects = &max_objects;
        const CrcLog b = run(types, map, index, table, on);
        std::printf("%s: %zu placements, snapshots of up to %u drawable objects\n", name, map.objects.size(), max_objects);
        CHECK(same_log(a, b, "snapshots off vs on (600 ticks)"));
        CHECK(max_objects > 10);
        // Particle gates + land damage states read from the XML (R4 asks).
        uint32_t culling = 0, below = 0, damage = 0;
        for (objects::TypeIndex t = 0; t < table.size(); ++t) {
            culling += table[t].allow_particle_model_culling ? 1u : 0u;
            below += table[t].no_particle_below_detail > 0.0f ? 1u : 0u;
            damage += table[t].damage_thresholds.empty() ? 0u : 1u;
        }
        std::printf("%s: type table: %u Allow_Particle_Model_Culling, %u No_Particle_Below_Detail_Level, %u with damage states\n",
                    name, culling, below, damage);
        // R1 (TACTICAL_GAPS §6.3): no mode test - the same types carry their Land_Damage_* states on space maps too.
        CHECK(damage > 0);
    }
}

// Damage _ALT index rule (SnapshotObject::alt).
static void test_damage_alt() {
    render::SnapshotTypeInfo t;
    CHECK(render::damage_alt_index(t, 0.5f) == 0);  // no damage states
    t.damage_thresholds = {1.0f, 0.66f, 0.33f, 0.0f};
    t.damage_alternates = {0, 1, 2, 3};
    CHECK(render::damage_alt_index(t, 1.0f) == 0);
    CHECK(render::damage_alt_index(t, 0.8f) == 0);
    CHECK(render::damage_alt_index(t, 0.66f) == 1);
    CHECK(render::damage_alt_index(t, 0.5f) == 1);
    CHECK(render::damage_alt_index(t, 0.2f) == 2);
    CHECK(render::damage_alt_index(t, 0.0f) == 3);
    CHECK(render::damage_alt_index(t, std::nanf("")) == 0);
    t.damage_alternates = {0, 1};  // shorter list wins
    CHECK(render::damage_alt_index(t, 0.0f) == 1);
}

// #335: the map placement tilt. object_transform of a snapshot object with yaw facing z and tilt (x, y) = retail's
// matrix Rz(z) Ry(y) Rx(x) Rz(90) = terrain::placement_transform of (x, y, z) degrees.
static void test_placement_tilt() {
    constexpr float k = 0.017453292519943295f;
    const float rots[][3] = {{0, 0, 0}, {12, 0, 0}, {0, -25, 90}, {30, 45, 210}, {-80, 170, 33.5f}, {5, 3, -120}};
    for (const auto& r : rots) {
        const float pos[3] = {4, -7, 2};
        const assets::Mat3x4 p = terrain::placement_transform(pos, r, 1.5f);
        render::SnapshotObject o;
        o.position = {4, -7, 2};
        o.facing = {std::cos(r[2] * k), std::sin(r[2] * k), 0};
        o.tilt_x = r[0] * k;
        o.tilt_y = r[1] * k;
        const assets::Mat3x4 m = render::object_transform(o, 1.5f);
        bool same = true;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j) same = same && near(p.m[i][j], m.m[i][j], 1e-4f);
        CHECK(same);
    }
    // x alone rolls the object about its nose, whatever the yaw.
    render::SnapshotObject o;
    o.facing = {0, 1, 0};
    o.tilt_x = 90.0f * k;
    const assets::Mat3x4 m = render::object_transform(o, 1.0f);
    CHECK(near3v(column(m, 1), {0, -1, 0}, 1e-5f));  // the nose (-Y) stays
    CHECK(near3v(column(m, 0), {0, 0, 1}, 1e-5f));   // the left side goes up
}

#ifdef ALAMO_SIM_HAVE_BATTLES
// #1203: during a battle a combat unit's health, fraction and damage ALT come from CombatSystem (damage and repair write
// it, never the store); a unit combat does not know, a corpse and a unit combat has removed keep the store's values.
static void test_battle_health() {
    namespace cb = tactical::combat;
    cb::CombatData cd;
    cb::UnitDesc ship;
    ship.name = "Ship";
    ship.tactical_health = 1000.0f;
    ship.radius = 50.0f;
    cd.units.push_back(ship);
    cb::CombatSystem combat(cd, cb::CombatConfig{}, std::vector<cb::PlayerInfo>{cb::PlayerInfo{}, cb::PlayerInfo{}});
    SimRng rng{7u};
    combat.bind_rng(&rng);
    for (objects::ObjectId id : {1, 2, 4}) {
        cb::UnitSpawn sp;
        sp.id = id;
        sp.desc = 0;
        sp.owner = 0;
        CHECK(combat.add_unit(sp, 1, rng));
    }
    const float mx = combat.max_health(1);
    CHECK(mx > 0.0f);
    combat.set_health(1, mx * 0.4f);  // hit down to 40%
    combat.set_health(2, mx * 0.4f);
    combat.set_health(2, mx);         // ... and repaired back to full
    combat.set_health(4, mx * 0.5f);
    render::SimSnapshot s;
    for (int32_t id : {1, 2, 3, 4}) {
        render::SnapshotObject o;
        o.id = id;
        o.type = objects::kNone;
        o.health = 1000.0f;  // the store's spawn value
        o.health_fraction = 1.0f;
        s.objects.push_back(o);
    }
    s.objects[3].flags = render::kSnapCorpse;
    test::StubBattleView v;
    render::apply_battle_state(v, s, nullptr, nullptr);  // no combat system: the store's values stay
    CHECK(s.objects[0].health_fraction == 1.0f);
    v.combat = &combat;
    render::apply_battle_state(v, s, nullptr, nullptr);
    CHECK(near(s.objects[0].health_fraction, 0.4f, 1e-6f) && near(s.objects[0].health, mx * 0.4f, 1e-3f));
    CHECK(s.objects[1].health_fraction == 1.0f);                                            // repaired
    CHECK(s.objects[2].health_fraction == 1.0f && s.objects[2].health == 1000.0f);          // not a combat unit
    CHECK(s.objects[3].health_fraction == 1.0f);                                            // corpse
    {  // #734 0x437b60: a space combat unit inside a nebula field (not the field, not a non-unit, not a corpse)
        tactical::abilities::SpaceField neb;
        neb.id = 99;
        neb.kinds = tactical::abilities::kFieldNebula;
        neb.x = 100.0f;
        neb.y = 0.0f;
        neb.radius = 50.0f;
        tactical::abilities::SpaceField ion = neb;
        ion.id = 98;
        ion.kinds = tactical::abilities::kFieldIonStorm;
        ion.x = -100.0f;
        v.fields = {neb, ion};
        s.objects[0].position = {120.0f, 10.0f, 0.0f};   // inside the nebula
        s.objects[1].position = {-100.0f, 0.0f, 0.0f};   // inside the ion storm only
        s.objects[2].position = {100.0f, 0.0f, 0.0f};    // not a combat unit
        render::apply_battle_state(v, s, nullptr, nullptr);
        CHECK(!s.objects[0].in_nebula);  // land: no nebula state
        v.space = true;
        render::apply_battle_state(v, s, nullptr, nullptr);
        CHECK(s.objects[0].in_nebula && !s.objects[1].in_nebula && !s.objects[2].in_nebula && !s.objects[3].in_nebula);
        v.space = false;
        v.fields.clear();
    }
    std::printf("  battle health: fraction %.3f after a 60%% hit\n", s.objects[0].health_fraction);
}

// #728: apply_battle_state copies each hardpoint's turret pose (pitch, yaw) when the combat list matches the type's.
static void test_battle_turret() {
    namespace cb = tactical::combat;
    cb::CombatData cd;
    cb::HardpointDesc gun;
    gun.kind = cb::HardpointKind::WeaponLaser;
    gun.health = 100.0f;
    gun.turret = true;
    gun.turret_model = true;
    gun.turret_rotate_speed = 5.0f;
    gun.turret_rest.yaw = 30.0f;  // no target: the turret slews to its rest pose, 2 x 5 degrees per update
    cd.hardpoints.push_back(gun);
    cb::UnitDesc ship;
    ship.name = "Ship";
    ship.tactical_health = 1000.0f;
    ship.radius = 50.0f;
    ship.hardpoints = {0};
    cd.units.push_back(ship);
    cb::CombatConfig cfg;
    cfg.hardpoint_health_multiplier = 1.0f;
    cb::CombatSystem combat(cd, cfg, std::vector<cb::PlayerInfo>{cb::PlayerInfo{}, cb::PlayerInfo{}});
    SimRng rng{7u};
    combat.bind_rng(&rng);
    cb::UnitSpawn sp;
    sp.id = 1;
    sp.desc = 0;
    sp.owner = 0;
    CHECK(combat.add_unit(sp, 1, rng));
    const tactical::TreeSet trees(2);
    combat.tick(1, trees, rng);
    float pitch = 0.0f, yaw = 0.0f;
    CHECK(combat.hardpoint_turret_pose(1, 0, pitch, yaw) && yaw > 0.0f);
    render::SimSnapshot s;
    for (int32_t id : {1, 2}) {
        render::SnapshotObject o;
        o.id = id;
        o.type = objects::kNone;
        o.hardpoint_first = static_cast<uint32_t>(s.hardpoint_destroyed.size());
        o.hardpoint_count = id == 1 ? 1u : 2u;  // 2: no combat unit (its list does not match)
        s.hardpoint_destroyed.resize(s.hardpoint_destroyed.size() + o.hardpoint_count, 0);
        s.objects.push_back(o);
    }
    test::StubBattleView v;
    render::apply_battle_state(v, s, nullptr, nullptr);
    CHECK(s.hardpoint_turret.empty());  // no combat system
    v.combat = &combat;
    render::apply_battle_state(v, s, nullptr, nullptr);
    CHECK(s.hardpoint_turret.size() == 6 && s.hardpoint_turret[0] == pitch && s.hardpoint_turret[1] == yaw);
    CHECK(s.hardpoint_turret.size() == 6 && s.hardpoint_turret[2] == 0.0f && s.hardpoint_turret[5] == 0.0f);
    render::InterpolatedFrame f;
    render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s), 1.0f, render::InterpMode::Original, f);
    CHECK(f.current().hardpoint_turret == s.hardpoint_turret);
    // a TURRET unit: its movement turret elevation / yaw (unit 2 here); a corpse and a unit without movement stay 0
    v.unit(2).movable = true;
    v.unit(2).movement.turret_elevation = 12.0f;
    v.unit(2).movement.turret_yaw = -40.0f;
    render::apply_battle_state(v, s, nullptr, nullptr);
    CHECK(s.objects[1].turret_pitch == 12.0f && s.objects[1].turret_yaw == -40.0f);
    CHECK(s.objects[0].turret_pitch == 0.0f && s.objects[0].turret_yaw == 0.0f);
    // #728: a HOLSTER_WEAPON hero's draw amount; -1 for objects without one
    v.unit(2).holster = 0.25f;
    render::apply_battle_state(v, s, nullptr, nullptr);
    CHECK(s.objects[1].holster == 0.25f && s.objects[0].holster == -1.0f);
    render::SimSnapshot prev = s;
    prev.objects[1].turret_yaw = -20.0f;
    render::interpolate(&prev, std::make_shared<const render::SimSnapshot>(s), 0.5f, render::InterpMode::Smooth, f);
    CHECK(f.objects.size() == 2 && near(f.objects[1].turret_yaw, -30.0f, 1e-3f) && f.objects[1].turret_pitch == 12.0f);
    std::printf("  battle turret: yaw %.1f after one update toward the 30 degree rest\n", yaw);
}

// #1294 the state effects of one applied special on its target (special_target_states)
static void test_special_target_states() {
    namespace ab = tactical::abilities;
    std::vector<render::AbilityFxInput::State> st;
    ab::SpecialAbilityDesc leech;
    leech.cls = ab::SpecialClass::LeechShields;
    leech.look.leech_effect = "Leech_Effect";
    leech.look.target_particle_effect = "Ignored";  // only Earthquake / Telekinesis list Target_Particle_Effect
    // ledger: verifies Leech_Shields_Ability.Leech_Effect
    render::special_target_states(leech, 7, st);
    CHECK(st.size() == 1 && st[0].target == 7 && st[0].percent == render::kEffectLeech && st[0].particle == "Leech_Effect" &&
          st[0].bones.empty());
    st.clear();
    render::special_target_states(leech, objects::kNoObjectId, st);  // no victim: nothing
    CHECK(st.empty());
    ab::SpecialAbilityDesc quake;
    quake.cls = ab::SpecialClass::Earthquake;
    quake.look.target_particle_effect = "Earthquake_Dust_Particles";
    quake.look.target_particle_bones = {"B_Root", "ROOT"};
    quake.look.leech_effect = "Ignored";
    render::special_target_states(quake, 3, st);
    CHECK(st.size() == 1 && st[0].percent == render::kEffectTargetState && st[0].particle == "Earthquake_Dust_Particles" &&
          st[0].bones == "B_Root,ROOT");
    st.clear();
    {  // #1294 the visual events' particles (visual_particle)
        ab::SpecialAbilityDesc bribe;
        bribe.cls = ab::SpecialClass::TacticalBribe;
        bribe.look.bribed_effect_small = "Bribed_Particle_Effect_Small";
        bribe.look.target_particle_effect = "T";
        bribe.look.target_particle_bones = {"B_A", "B_B"};
        bribe.look.stunned_effect = "S";
        std::string p, b = "stale";
        // ledger: verifies Tactical_Bribe_Ability.Bribed_Effect_Small
        render::visual_particle(static_cast<uint8_t>(ab::AbilityVisualKind::Bribed), bribe, "B_HEAD", p, b);
        CHECK(p == "Bribed_Particle_Effect_Small" && b.empty());
        render::visual_particle(static_cast<uint8_t>(ab::AbilityVisualKind::TargetParticle), bribe, "B_HEAD", p, b);
        CHECK(p == "T" && b == "B_A,B_B");
        render::visual_particle(static_cast<uint8_t>(ab::AbilityVisualKind::StunnedEffect), bribe, "B_HEAD", p, b);
        CHECK(p == "S" && b == "B_HEAD");
    }
    {  // #1294 Start_Lightning_Frame_Number (0x6fd880): FL_Attack from clip frame N on; Emperor N = 8
        // ledger: verifies Tractor_Beam_Attack_Ability.Start_Lightning_Frame_Number
        CHECK(!render::force_lightning_shows(0x28, 7.5f, 8.0f) && render::force_lightning_shows(0x28, 8.0f, 8.0f));
        CHECK(render::force_lightning_shows(0x28, 0.0f, 0.0f) && !render::force_lightning_shows(0x27, 20.0f, 8.0f));
        CHECK(!render::force_lightning_shows(-1, -1.0f, 0.0f));
    }
    {  // #1294 Blast's Charging_Effect / Charged_Effect on the caster by phase (0x71c0b0 / 0x71c190)
        // ledger: verifies Blast_Ability.Charging_Effect
        // ledger: verifies Blast_Ability.Charged_Effect
        ab::SpecialAbilityDesc blast;
        blast.cls = ab::SpecialClass::Blast;
        blast.look.blast_charging_effect = "Charging_Effect_FX";
        blast.look.blast_charged_effect = "Charged_Effect_FX";
        std::vector<render::AbilityFxInput::State> bs;
        render::special_owner_states(blast, 4, 0, bs);
        CHECK(bs.size() == 1 && bs[0].target == 4 && bs[0].percent == render::kEffectBlastCharging && bs[0].particle == "Charging_Effect_FX");
        bs.clear();
        render::special_owner_states(blast, 4, 1, bs);
        CHECK(bs.size() == 1 && bs[0].percent == render::kEffectBlastCharged && bs[0].particle == "Charged_Effect_FX");
        bs.clear();
        blast.look.blast_charged_effect.clear();  // FoC Peacebringer_Blast: both empty, nothing
        render::special_owner_states(blast, 4, 1, bs);
        render::special_owner_states(leech, 4, 0, bs);  // another class: nothing
        CHECK(bs.empty());
    }
    leech.look.leech_effect.clear();  // FoC data without the row: nothing
    render::special_target_states(leech, 7, st);
    CHECK(st.empty());
}

// #734 the Earthquake / Telekinesis target poses (earthquake_pose / telekinesis_pose; RE comment on #734).
// ledger: verifies GameConstants.Earthquake_Shake_Speed
// ledger: verifies GameConstants.Earthquake_Shake_Magnitude
// ledger: verifies GameConstants.Telekinesis_Hover_Height
// ledger: verifies GameConstants.Telekinesis_Max_Bob_Height
// ledger: verifies GameConstants.Telekinesis_Max_Wobble_Angle
// ledger: verifies GameConstants.Telekinesis_Wobble_Cycle_Time
// ledger: verifies GameConstants.Telekinesis_Wobble_Fade_Time
static void test_target_poses() {
    const render::TargetPoseConstants c;  // FoC: speed 1, magnitude (0, 0, 0.7); 22, 3, 5 deg, 1.5 s, 1 s
    const auto near = [](float a, float b) { return std::fabs(a - b) <= 1e-4f; };
    {  // Earthquake: x / y stay 0 with FoC's magnitude; |z| <= 0.7 x s, s = elapsed / 2 s; nothing at the apply frame.
        render::TargetPose p = render::earthquake_pose(c, 2.0f, 9, 100, 100, 30);
        CHECK(p.offset.x == 0.0f && p.offset.y == 0.0f && p.offset.z == 0.0f);
        float zmax = 0.0f;
        bool moved = false;
        for (uint32_t f = 101; f < 400; ++f) {
            p = render::earthquake_pose(c, 2.0f, 9, 100, f, 30);
            const float s = std::min(1.0f, static_cast<float>(f - 100) / 60.0f);
            CHECK(p.offset.x == 0.0f && p.offset.y == 0.0f && std::fabs(p.offset.z) <= 0.7f * s + 1e-5f);
            zmax = std::max(zmax, std::fabs(p.offset.z));
            if (f > 160 && p.offset.z != render::earthquake_pose(c, 2.0f, 9, 100, f - 1, 30).offset.z) moved = true;
        }
        CHECK(zmax > 0.35f && moved);  // a new hop every frame at full intensity
        // Earthquake_Shake_Speed 4: at full intensity a hop lasts 4 frames, the offset lerps between the hop targets.
        render::TargetPoseConstants slow = c;
        slow.earthquake_shake_speed = 4.0f;
        slow.earthquake_shake_magnitude[0] = 2.0f;
        float x[13];
        for (uint32_t k = 0; k < 13; ++k) x[k] = render::earthquake_pose(slow, 2.0f, 9, 100, 300 + k, 30).offset.x;
        int kinks = 0;  // slope changes: only at hop edges, one in 4 frames
        for (uint32_t k = 1; k < 12; ++k) {
            CHECK(std::fabs(x[k]) <= 2.0f);
            if (!near(x[k + 1] - x[k], x[k] - x[k - 1])) ++kinks;
        }
        CHECK(kinks >= 1 && kinks <= 3);
    }
    // Telekinesis: the lift over 0.75 s (Telekinesis_Hover_Height 22), then hover 22 + sin x 3 (Telekinesis_Max_Bob_Height)
    // with the wobble (Telekinesis_Max_Wobble_Angle 5, Telekinesis_Wobble_Cycle_Time 1.5) fading in over 1 s
    // (Telekinesis_Wobble_Fade_Time).
    {
        render::TargetPose p = render::telekinesis_pose(c, 0.75f, 1, 0, 0, 30);
        CHECK(p.offset.z == 0.0f && p.roll == 0.0f && p.pitch == 0.0f);
        p = render::telekinesis_pose(c, 0.75f, 1, 0, 11, 30);  // s = 11 / 22.5
        CHECK(near(p.offset.z, 22.0f * (11.0f / 30.0f) / 0.75f));
        p = render::telekinesis_pose(c, 0.75f, 2, 0, 23, 30);  // hold from frame ceil(22.5) = 23: p = 0, fade 0
        CHECK(near(p.offset.z, 22.0f) && near(p.roll, 0.0f) && near(p.pitch, 0.0f));
        p = render::telekinesis_pose(c, 0.75f, 2, 0, 23 + 15, 30);  // 0.5 s: p = 1/3, fade 0.5
        const float a = 6.2831855f / 3.0f, w = 5.0f * 0.5f * 3.14159265f / 180.0f;
        CHECK(near(p.offset.z, 22.0f + std::sin(a) * 3.0f) && near(p.roll, std::cos(a) * w) && near(p.pitch, std::sin(a) * w));
        p = render::telekinesis_pose(c, 0.75f, 2, 0, 23 + 45, 30);  // 1.5 s: one full cycle, fade 1
        CHECK(near(p.offset.z, 22.0f) && near(p.roll, 5.0f * 3.14159265f / 180.0f) && std::fabs(p.pitch) < 1e-4f);
    }
}

#endif

#ifdef ALAMO_SIM_HAVE_BATTLES
// #1905 (03): coherent publication of poses, pinned immutable tables, timing, copied HUD payload and committed
// event batches across simulation and presentation.
static void test_published_snapshot_exchange(const render::SyntheticSimWorld& w) {
    // Structural check: PublishedSnapshot carries only immutable shared_ptr / value data (no borrowed pointers).
    static_assert(std::is_same_v<decltype(render::PublishedSnapshot::snapshot), std::shared_ptr<const render::SimSnapshot>>);
    static_assert(std::is_same_v<decltype(render::PublishedSnapshot::table), std::shared_ptr<const render::SnapshotTypeTable>>);
    static_assert(std::is_same_v<decltype(render::PublishedSnapshot::beam_styles), std::shared_ptr<const render::BeamStyleTable>>);
    static_assert(std::is_same_v<decltype(render::PublishedSnapshot::hud_payload), std::shared_ptr<const void>>);

    // Timing interpolation: late frames clamp to 1.0, early frames to 0.0, discontinuities reset to 1.0.
    {
        render::SnapshotTiming tm;
        tm.period_ms = 33;
        tm.prior_completed_ns = 1'000'000'000ull;
        tm.completed_ns = 1'033'000'000ull;
        CHECK(near(render::snapshot_alpha(tm, 1'033'000'000ull), 0.0f));
        CHECK(near(render::snapshot_alpha(tm, 1'049'500'000ull), 0.5f));
        CHECK(near(render::snapshot_alpha(tm, 1'066'000'000ull), 1.0f));
        CHECK(near(render::snapshot_alpha(tm, 9'000'000'000ull), 1.0f));  // late frame clamped
        tm.discontinuity = true;
        CHECK(near(render::snapshot_alpha(tm, 1'040'000'000ull), 1.0f));  // discontinuity resets interpolation
        tm.discontinuity = false;
        tm.paused = true;
        CHECK(near(render::snapshot_alpha(tm, 1'040'000'000ull), 1.0f));
    }

    jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
    render::SimSession session(w.types, sim_js, w.map, *w.index);
    sim::SimHost& host = session.host();
    objects::ObjectStore& st = host.modes().top()->primary();
    CHECK(!st.all_objects().empty());
    if (st.all_objects().empty()) return;
    const objects::ObjectHandle h = st.all_objects().front();

    auto table_v1 = std::make_shared<render::SnapshotTypeTable>();
    table_v1->build(w.types, objects::ModeKind::Space);
    auto beams_v1 = std::make_shared<render::BeamStyleTable>();
    render::BeamConstants bc;
    beams_v1->build(w.types, bc);

    render::SnapshotExchange exchange;
    struct FakeHud {
        uint64_t tick = 0;
        float health = 0.0f;
    };

    const auto capture_tick = [&](uint64_t gen, uint64_t mode, uint64_t completed_ns, uint64_t prior_ns,
                                  bool discontinuity, std::shared_ptr<const render::SnapshotTypeTable> tbl,
                                  std::shared_ptr<const render::SimSnapshot>& prev_ref,
                                  const render::SimSnapshot& inline_ref) {
        const auto t0 = std::chrono::steady_clock::now();
        auto snap = std::make_shared<render::SimSnapshot>();
        render::SnapshotFill in;
        in.table = tbl.get();
        in.beam_styles = beams_v1.get();
        in.prev = prev_ref.get();
        in.local_player = 0;
        CHECK(render::fill_snapshot(host, nullptr, in, *snap, jobs::make_parallel_for(sim_js)));
        // Matched poses with inline reference.
        CHECK(snap->tick == inline_ref.tick && snap->objects.size() == inline_ref.objects.size());
        if (!snap->objects.empty() && !inline_ref.objects.empty())
            CHECK(near(snap->objects[0].position.x, inline_ref.objects[0].position.x));

        auto hud = std::make_shared<FakeHud>(FakeHud{snap->tick, snap->objects.empty() ? 0.0f : snap->objects[0].health});
        const double copy_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const size_t copy_bytes = render::snapshot_bytes(*snap) + sizeof(FakeHud);

        render::PublishedSnapshot pub;
        pub.snapshot = snap;
        pub.table = std::move(tbl);
        pub.beam_styles = beams_v1;
        pub.hud_payload = std::move(hud);
        pub.timing.generation = gen;
        pub.timing.mode_instance = mode;
        pub.timing.tick = snap->tick;
        pub.timing.completed_ns = completed_ns;
        pub.timing.prior_completed_ns = discontinuity ? 0 : prior_ns;
        pub.timing.period_ms = 33;
        pub.timing.discontinuity = discontinuity;
        pub.copy_bytes = copy_bytes;
        pub.copy_ms = copy_ms;

        std::vector<render::SnapshotEvent> evs(2);
        evs[0] = {0, snap->tick, 1, {static_cast<uint8_t>(snap->tick & 0xFF)}};
        evs[1] = {0, snap->tick, 2, {static_cast<uint8_t>((snap->tick + 1) & 0xFF)}};
        prev_ref = snap;
        return exchange.publish(std::move(pub), std::move(evs));
    };

    std::shared_ptr<const render::SimSnapshot> prev_snap;
    const auto fill_inline = [&](const render::SnapshotTypeTable& tbl) {
        render::SimSnapshot s;
        render::SnapshotFill in;
        in.table = &tbl;
        in.beam_styles = beams_v1.get();
        in.local_player = 0;
        CHECK(render::fill_snapshot(host, nullptr, in, s, serial_for));
        return s;
    };

    // Tick 1 and Tick 2.
    host.tick_once();
    st.set_position(h, {110.0f, 20.0f, 0.0f});
    const uint64_t c1 = capture_tick(1, 1, 1'000'000'000ull, 0, true, table_v1, prev_snap, fill_inline(*table_v1));
    CHECK(c1 == 2);

    host.tick_once();
    st.set_position(h, {130.0f, 25.0f, 0.0f});
    const uint64_t c2 = capture_tick(1, 1, 1'033'000'000ull, 1'000'000'000ull, false, table_v1, prev_snap, fill_inline(*table_v1));
    CHECK(c2 == 4);

    // Hold tick 2's acquired pair across an entire frame while simulation advances 5 more ticks and swaps table_v2.
    const render::SnapshotExchange::Pair held = exchange.acquire();
    CHECK(held.prev && held.curr && held.event_cursor == 4);
    CHECK(render::SnapshotExchange::verify_retained_pair(held));
    CHECK(held.prev->timing.tick == 1 && held.curr->timing.tick == 2);
    CHECK(held.curr->table == table_v1 && held.curr->beam_styles == beams_v1);
    CHECK(held.curr->copy_bytes > 0 && held.curr->copy_ms >= 0.0);
    const float held_prev_x = held.prev->snapshot->objects[0].position.x;
    const float held_curr_x = held.curr->snapshot->objects[0].position.x;
    const uint64_t held_hud_tick = std::static_pointer_cast<const FakeHud>(held.curr->hud_payload)->tick;

    // Event batch was committed BEFORE cursor exposure.
    std::vector<render::SnapshotEvent> drained;
    exchange.peek_events(held.event_cursor, drained);
    CHECK(drained.size() == 4 && drained.front().sequence == 1 && drained.back().sequence == 4);

    // Copy-on-write table v2 and advance 5 more ticks while presentation stalls holding `held`.
    auto table_v2 = std::make_shared<render::SnapshotTypeTable>(*table_v1);
    table_v2->set_owner_display_colors({materials::float4{0.1f, 0.9f, 0.2f, 1.0f}});
    const size_t bytes_before_stall = exchange.retained_bytes();
    for (int k = 0; k < 5; ++k) {
        host.tick_once();
        st.set_position(h, {200.0f + static_cast<float>(k) * 50.0f, 30.0f, 0.0f});
        capture_tick(1, 1, 1'066'000'000ull + static_cast<uint64_t>(k) * 33'000'000ull,
                     1'033'000'000ull + static_cast<uint64_t>(k) * 33'000'000ull, false, table_v2, prev_snap,
                     fill_inline(*table_v2));
    }
    // Held pair from tick 2 must remain completely unchanged!
    CHECK(held.prev->snapshot->objects[0].position.x == held_prev_x);
    CHECK(held.curr->snapshot->objects[0].position.x == held_curr_x);
    CHECK(std::static_pointer_cast<const FakeHud>(held.curr->hud_payload)->tick == held_hud_tick);
    CHECK(held.curr->table == table_v1 && held.curr->table->owner_display_colors().empty());

    // Bounded retention: exchange keeps only latest pair (prev + curr) + pending events.
    const size_t stalled_bytes = exchange.retained_bytes();
    CHECK(stalled_bytes >= bytes_before_stall && exchange.pending_event_count() == 14);
    exchange.acknowledge_events(exchange.committed_cursor());
    CHECK(exchange.pending_event_count() == 0 && exchange.retained_bytes() < stalled_bytes);

    // Discontinuity / mode switch resets interpolation history (`prev == nullptr`).
    host.tick_once();
    capture_tick(1, 2, 2'000'000'000ull, 1'200'000'000ull, false, table_v2, prev_snap, fill_inline(*table_v2));
    const render::SnapshotExchange::Pair after_mode = exchange.acquire();
    CHECK(after_mode.curr && after_mode.prev == nullptr && after_mode.curr->timing.mode_instance == 2);
}
#endif

#ifdef ALAMO_SIM_HAVE_BATTLES
// #1906 (04a): pose inputs, sub-mesh visibility, flame proxies, emitter overrides, weather and fog data captured
// into PublishedAppearance leave the next draw bit-identical even after the session, battle view and exchange are destroyed.
static void test_appearance_after_session_teardown(const render::SyntheticSimWorld& w) {
    // Build a tiny synthetic model with 2 meshes (one hideable by Lua Hide_Sub_Object) and 2 particle proxies
    // (one hideable by spent flame proxy, one controlled by Show_Emitter group bit).
    auto asset = std::make_shared<assets::ModelAsset>();
    asset->name = "TEST_APPEARANCE.ALO";
    asset->skeleton.names = {"Root"};
    asset->skeleton.parents = {-1};
    asset->skeleton.visible = {1};
    asset->skeleton.bind_local = {assets::Mat3x4::identity()};
    asset->skeleton.finalize();
    asset->meshes.resize(2);
    asset->meshes[0].name = "Hull";
    asset->meshes[1].name = "Turret_Hide";
    asset->proxies.resize(2);
    asset->proxies[0].name = "P_Flame_Proxy";
    asset->proxies[0].bone = 0;
    asset->proxies[1].name = "pgw_smoke";
    asset->proxies[1].bone = 0;
    render::GpuModel fake_model;
    fake_model.asset = asset;

    struct FakeModels final : render::SimModelSource {
        const render::GpuModel* m = nullptr;
        const render::GpuModel* type_model(objects::TypeIndex) override { return m; }
        const render::GpuModel* named_model(const std::string&) override { return m; }
    };
    FakeModels models;
    models.m = &fake_model;

    render::SnapshotExchange::Pair held;
    std::vector<render::Instance> inst_before, bg_before;
    render::SimInstanceStats stats_before{};
    std::vector<uint8_t> mask_before;

    size_t pose_bytes_before = 0;
    {
        auto sim_js = std::make_unique<jobs::JobSystem>(jobs::JobSystemConfig{2});
        render::SimSessionSpec ss;
        ss.anim_files = w.files.get();
        auto session = std::make_unique<render::SimSession>(w.types, *sim_js, w.map, *w.index, ss);
        auto table = std::make_shared<render::SnapshotTypeTable>();
        table->build(w.types, objects::ModeKind::Space);
        auto beams = std::make_shared<render::BeamStyleTable>();
        render::BeamConstants bc;
        beams->build(w.types, bc);

        session->host().tick_once();
        session->host().tick_once();
        auto snap = std::make_shared<render::SimSnapshot>();
        auto bv = std::make_unique<test::StubBattleView>();
        bv->space = true;
        bv->fog_on = true;
        bv->fog_view.valid = true;
        bv->fog_view.width = 2;
        bv->fog_view.height = 2;
        bv->fog_view.box = {-100.0f, -100.0f, 100.0f, 100.0f};
        bv->fog_view.cell_w = 100.0f;
        bv->fog_view.cell_h = 100.0f;
        const std::vector<uint8_t> fstate{0, 2, 1, 2};
        const std::vector<uint8_t> ffade{0, 255, 128, 255};
        bv->fog_view.state = fstate;
        bv->fog_view.fade = ffade;

        render::SnapshotFill fill;
        fill.table = table.get();
        fill.beam_styles = beams.get();
        fill.local_player = 0;
        fill.draw_fog = true;
        CHECK(render::fill_snapshot(session->host(), bv.get(), fill, *snap, jobs::make_parallel_for(*sim_js)));
        CHECK(snap->objects.size() >= 3 && snap->fog != nullptr);
        if (snap->objects.size() < 3) return;

        auto app = std::make_shared<render::PublishedAppearance>();
        app->hidden_meshes[snap->objects[0].id] = {"Turret_Hide"};
        app->hidden_proxies[snap->objects[1].id] = "P_Flame_Proxy";
        app->emitter_overrides[snap->objects[2].id] = render::PublishedEmitterOverride{0x0u, 0x08u};
        app->environment_index = 2;
        app->weather.active = true;
        app->weather.emitter = "Rain_Heavy";
        app->weather.emitter_intensity = 0.75f;
        app->weather.lightning = 0.4f;
        app->weather.fog_alpha = 0.3f;
        app->fog_master = true;
        app->fog_distance = false;
        app->fow_render_hidden = false;
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
        {
            CHECK(session->anim_world() != nullptr);
            auto poses = std::make_shared<render::AnimPoseCache>();
            poses->update(session->anim_world(), jobs::make_parallel_for(*sim_js));
            pose_bytes_before = poses->byte_size();
            CHECK(pose_bytes_before >= sizeof(render::AnimPoseCache));
            app->anim_pose_bytes = pose_bytes_before;
            app->anim_poses = std::move(poses);
        }
#endif
        CHECK(render::appearance_bytes(*app) > sizeof(render::PublishedAppearance));

        render::PublishedSnapshot pub;
        pub.snapshot = snap;
        pub.table = table;
        pub.beam_styles = beams;
        pub.appearance = app;
        pub.timing.generation = 1;
        pub.timing.mode_instance = 1;
        pub.timing.tick = snap->tick;
        pub.timing.discontinuity = true;
        pub.copy_bytes = render::snapshot_bytes(*snap) + render::appearance_bytes(*app);

        auto exchange = std::make_unique<render::SnapshotExchange>();
        exchange->publish(std::move(pub));
        held = exchange->acquire();

        // Build draw instances BEFORE destroying the session, battle view and exchange.
        render::InterpolatedFrame frame;
        render::interpolate(nullptr, held.curr->snapshot, 1.0f, render::InterpMode::Original, frame);
        render::SimInstanceBuilder builder(*held.curr->table);
        const auto appearance = held.curr->appearance;
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
        builder.set_pose_source([appearance](objects::ObjectId id, const render::GpuModel& model) {
            const auto* poses = static_cast<const render::AnimPoseCache*>(appearance->anim_poses.get());
            return (poses && model.asset) ? poses->pose(id, model.asset->skeleton.names.size())
                                          : std::span<const assets::Mat3x4>{};
        });
        builder.set_visibility_source([appearance](objects::ObjectId id, const render::GpuModel& model) {
            const auto* poses = static_cast<const render::AnimPoseCache*>(appearance->anim_poses.get());
            return (poses && model.asset) ? poses->visibility(id, model.asset->skeleton.names.size())
                                          : std::span<const uint8_t>{};
        });
#endif
        builder.set_hidden_mesh_source([appearance](objects::ObjectId id) { return appearance->hidden_sub_objects(id); });
        builder.set_hidden_proxy_source([appearance](objects::ObjectId id) { return appearance->hidden_proxy(id); });
        builder.set_emitter_source([appearance](objects::ObjectId id) {
            const auto ov = appearance->emitter_override(id);
            return render::SimInstanceBuilder::EmitterOverride{ov.show, ov.hide};
        });
        builder.build(frame, models, inst_before, bg_before, &stats_before);
        const auto m = builder.mesh_mask(snap->objects[0].id);
        mask_before.assign(m.begin(), m.end());
        CHECK(stats_before.script_hidden_meshes >= 1);
        CHECK(stats_before.hidden_proxies >= 1);
        CHECK(stats_before.script_emitters >= 1);
        // Session, StubBattleView, JobSystem and SnapshotExchange are all destroyed leaving this scope!
    }

    // Draw again from the held publication AFTER complete session teardown.
    CHECK(held.curr && held.curr->snapshot && held.curr->table && held.curr->appearance);
    render::InterpolatedFrame frame_after;
    render::interpolate(nullptr, held.curr->snapshot, 1.0f, render::InterpMode::Original, frame_after);
    render::SimInstanceBuilder builder_after(*held.curr->table);
    const auto appearance = held.curr->appearance;
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
    CHECK(appearance->anim_poses != nullptr);
    CHECK(appearance->anim_pose_bytes == pose_bytes_before);
    builder_after.set_pose_source([appearance](objects::ObjectId id, const render::GpuModel& model) {
        const auto* poses = static_cast<const render::AnimPoseCache*>(appearance->anim_poses.get());
        return (poses && model.asset) ? poses->pose(id, model.asset->skeleton.names.size())
                                      : std::span<const assets::Mat3x4>{};
    });
    builder_after.set_visibility_source([appearance](objects::ObjectId id, const render::GpuModel& model) {
        const auto* poses = static_cast<const render::AnimPoseCache*>(appearance->anim_poses.get());
        return (poses && model.asset) ? poses->visibility(id, model.asset->skeleton.names.size())
                                      : std::span<const uint8_t>{};
    });
#endif
    builder_after.set_hidden_mesh_source([appearance](objects::ObjectId id) { return appearance->hidden_sub_objects(id); });
    builder_after.set_hidden_proxy_source([appearance](objects::ObjectId id) { return appearance->hidden_proxy(id); });
    builder_after.set_emitter_source([appearance](objects::ObjectId id) {
        const auto ov = appearance->emitter_override(id);
        return render::SimInstanceBuilder::EmitterOverride{ov.show, ov.hide};
    });
    std::vector<render::Instance> inst_after, bg_after;
    render::SimInstanceStats stats_after{};
    builder_after.build(frame_after, models, inst_after, bg_after, &stats_after);
    const auto m_after = builder_after.mesh_mask(held.curr->snapshot->objects[0].id);
    const std::vector<uint8_t> mask_after(m_after.begin(), m_after.end());

    CHECK(inst_after.size() == inst_before.size() && bg_after.size() == bg_before.size());
    CHECK(stats_after.drawn == stats_before.drawn &&
          stats_after.script_hidden_meshes == stats_before.script_hidden_meshes &&
          stats_after.hidden_proxies == stats_before.hidden_proxies &&
          stats_after.script_emitters == stats_before.script_emitters);
    CHECK(mask_after == mask_before && !mask_after.empty());
    for (size_t i = 0; i < inst_before.size() && i < inst_after.size(); ++i) {
        CHECK(inst_after[i].model == inst_before[i].model);
        CHECK(inst_after[i].alt == inst_before[i].alt);
        CHECK(std::memcmp(&inst_after[i].transform, &inst_before[i].transform, sizeof(inst_before[i].transform)) == 0);
    }
    CHECK(appearance->environment_index == 2 && appearance->weather.active && appearance->weather.emitter == "Rain_Heavy");
    CHECK(appearance->fog_master && !appearance->fog_distance && !appearance->fow_render_hidden);
    CHECK(held.curr->snapshot->fog && held.curr->snapshot->fog->state == std::vector<uint8_t>({0, 2, 1, 2}));
}
#endif


// #1911 (04b): One-tick effects (zaps, ability changes, hardpoint events, muzzles, foot plants, world effects)
// and accumulated particle steps survive skipped renders, repeated frames, and minimized windows without duplicates.
static void test_ordered_transient_effects_04b() {
    auto build_tick_snapshot = [](uint64_t tick, const render::SimSnapshot* prev) {
        auto snap = std::make_shared<render::SimSnapshot>();
        snap->tick = tick;
        render::SnapshotObject unit;
        unit.id = 42;
        unit.type = 1;
        unit.owner = 0;
        unit.position = {static_cast<float>(tick) * 10.0f, 0.0f, 0.0f};
        unit.facing = {1.0f, 0.0f, 0.0f};
        // Ability bit 3 active on ticks 1..2, stealth on at tick 3..5.
        if (tick == 1 || tick == 2) unit.ability_bits[0] = (uint64_t{1} << 3);
        if (tick >= 3 && tick <= 5) unit.flags |= render::kSnapStealthMeshes;
        snap->objects.push_back(unit);

        // Compute ability changes strictly from consecutive captures (prev -> snap).
        render::set_snapshot_ability_events(*snap, prev);

        // Continuous tractor beam present every tick (must survive repeated frames).
        render::SnapshotBeam tractor;
        tractor.owner = 42;
        tractor.kind = render::kBeamTractor;
        tractor.frame = static_cast<uint32_t>(tick);
        snap->beams.push_back(tractor);

        // One-tick transient effects on specific ticks.
        if (tick == 1) {
            render::SnapshotBeam zap;
            zap.owner = 42;
            zap.kind = render::kBeamLaserZap;
            zap.frame = 1;
            snap->beams.push_back(zap);
        }
        if (tick == 2) {
            snap->hardpoint_events.push_back({42, 0});
        }
        if (tick == 3) {
            snap->muzzles.push_back({42, "MUZZLE_00", -1, 3});
            snap->foot_plants.push_back({42, 0, {10.0f, 0.0f, 0.0f}, "FOOT_L"});
            snap->world_effects.push_back({1001, "FX_SHIELD_PEN", objects::kNoObjectId, {10.0f, 20.0f, 0.0f}});
        }
        if (tick == 5) {
            render::SnapshotBeam zap;
            zap.owner = 42;
            zap.kind = render::kBeamLaserZap;
            zap.frame = 5;
            snap->beams.push_back(zap);
        }
        if (tick == 7) {
            render::SnapshotBeam zap;
            zap.owner = 42;
            zap.kind = render::kBeamLaserZap;
            zap.frame = 7;
            snap->beams.push_back(zap);
        }
        return snap;
    };

    struct Trace {
        uint32_t particle_steps = 0;
        std::vector<uint32_t> zap_frames;
        std::vector<uint8_t> ability_kinds;
        std::vector<uint32_t> hardpoint_indices;
        std::vector<std::string> muzzles;
        std::vector<std::string> foot_plants;
        std::vector<std::string> world_effects;
    };

    auto record = [](Trace& t, const render::ConsumedTransientEffects& c, uint32_t steps) {
        t.particle_steps += steps;
        for (const auto& z : c.zaps) t.zap_frames.push_back(z.frame);
        for (const auto& a : c.ability_events) t.ability_kinds.push_back(static_cast<uint8_t>(a.kind));
        for (const auto& h : c.hardpoint_events) t.hardpoint_indices.push_back(h.index);
        for (const auto& m : c.muzzles) t.muzzles.push_back(m.bone);
        for (const auto& f : c.foot_plants) t.foot_plants.push_back(f.trigger);
        for (const auto& w : c.world_effects) t.world_effects.push_back(w.asset);
    };

    auto publish_tick = [&](render::SnapshotExchange& ex, std::shared_ptr<const render::SimSnapshot>& prev,
                            uint64_t tick) {
        auto snap = build_tick_snapshot(tick, prev.get());
        const uint32_t steps = prev ? static_cast<uint32_t>(tick - prev->tick) : 0u;
        render::PublishedSnapshot pub;
        pub.snapshot = snap;
        pub.timing.generation = 1;
        pub.timing.mode_instance = 1;
        pub.timing.tick = tick;
        pub.timing.discontinuity = !prev;
        std::vector<render::SnapshotEvent> evs;
        evs.push_back(render::make_transient_effect_event(*snap, tick, steps));
        ex.publish(std::move(pub), std::move(evs));
        prev = snap;
    };

    // 1. Inline reference: draw after every single tick (0..7).
    Trace inline_trace;
    {
        render::SnapshotExchange ex;
        render::TransientEffectCursor cursor;
        std::shared_ptr<const render::SimSnapshot> prev;
        for (uint64_t t = 0; t <= 7; ++t) {
            publish_tick(ex, prev, t);
            const auto pair = ex.acquire();
            const auto consumed = cursor.consume(ex, pair.event_cursor);
            render::InterpolatedFrame frame;
            render::interpolate(pair.prev ? pair.prev->snapshot.get() : nullptr, pair.curr->snapshot, 1.0f, render::InterpMode::Smooth, frame);
            render::apply_transient_effects_to_frame(frame, consumed);
            record(inline_trace, consumed, cursor.take_particle_steps());
        }
    }
    CHECK(inline_trace.particle_steps == 7);
    CHECK(inline_trace.zap_frames == std::vector<uint32_t>({1, 5, 7}));
    CHECK(inline_trace.hardpoint_indices == std::vector<uint32_t>({0}));
    CHECK(inline_trace.muzzles == std::vector<std::string>({"MUZZLE_00"}));
    CHECK(inline_trace.foot_plants == std::vector<std::string>({"FOOT_L"}));
    CHECK(inline_trace.world_effects == std::vector<std::string>({"FX_SHIELD_PEN"}));
    // Ability transitions: tick1 Activated, tick3 Deactivated + StealthOn, tick6 StealthOff.
    CHECK(inline_trace.ability_kinds == std::vector<uint8_t>({
        static_cast<uint8_t>(render::SnapshotAbilityKind::Activated),
        static_cast<uint8_t>(render::SnapshotAbilityKind::Deactivated),
        static_cast<uint8_t>(render::SnapshotAbilityKind::StealthOn),
        static_cast<uint8_t>(render::SnapshotAbilityKind::StealthOff),
    }));

    // 2. Skipped draws (3-tick render gap) + repeated draw frame: must match inline trace identically!
    Trace skipped_trace;
    {
        render::SnapshotExchange ex;
        render::TransientEffectCursor cursor;
        std::shared_ptr<const render::SimSnapshot> prev;
        publish_tick(ex, prev, 0);
        {
            const auto p0 = ex.acquire();
            const auto c0 = cursor.consume(ex, p0.event_cursor);
            record(skipped_trace, c0, cursor.take_particle_steps());
        }
        // Three-tick render gap: ticks 1, 2, 3 execute before a single draw.
        publish_tick(ex, prev, 1);
        publish_tick(ex, prev, 2);
        publish_tick(ex, prev, 3);
        const auto p3 = ex.acquire();
        const auto c3 = cursor.consume(ex, p3.event_cursor);
        render::InterpolatedFrame f3;
        render::interpolate(p3.prev ? p3.prev->snapshot.get() : nullptr, p3.curr->snapshot, 1.0f, render::InterpMode::Smooth, f3);
        render::apply_transient_effects_to_frame(f3, c3);
        // One-tick effects from ticks 1, 2 and 3 all present once, plus continuous tractor beam.
        CHECK(f3.events().beams.size() == 2);  // tractor + tick-1 zap
        CHECK(f3.events().hardpoint_events.size() == 1);
        CHECK(f3.events().muzzles.size() == 1);
        CHECK(f3.events().foot_plants.size() == 1);
        CHECK(f3.events().world_effects.size() == 1);
        record(skipped_trace, c3, cursor.take_particle_steps());

        // Repeated draw frame at tick 3: ZERO duplicate transient effects, ZERO extra particle steps, tractor kept!
        const auto p3_rep = ex.acquire();
        const auto c3_rep = cursor.consume(ex, p3_rep.event_cursor);
        CHECK(c3_rep.empty());
        CHECK(cursor.take_particle_steps() == 0);
        render::InterpolatedFrame f3_rep;
        render::interpolate(p3_rep.prev ? p3_rep.prev->snapshot.get() : nullptr, p3_rep.curr->snapshot, 1.0f, render::InterpMode::Smooth, f3_rep);
        render::apply_transient_effects_to_frame(f3_rep, c3_rep);
        CHECK(f3_rep.events().beams.size() == 1 && f3_rep.events().beams[0].kind == render::kBeamTractor);
        CHECK(f3_rep.events().hardpoint_events.empty() && f3_rep.events().muzzles.empty() && f3_rep.events().foot_plants.empty() &&
              f3_rep.events().ability_events.empty() && f3_rep.events().world_effects.empty());

        // Another gap: ticks 4, 5, 6, 7 then draw.
        publish_tick(ex, prev, 4);
        publish_tick(ex, prev, 5);
        publish_tick(ex, prev, 6);
        publish_tick(ex, prev, 7);
        const auto p7 = ex.acquire();
        const auto c7 = cursor.consume(ex, p7.event_cursor);
        record(skipped_trace, c7, cursor.take_particle_steps());
    }
    CHECK(skipped_trace.particle_steps == inline_trace.particle_steps);
    CHECK(skipped_trace.zap_frames == inline_trace.zap_frames);
    CHECK(skipped_trace.ability_kinds == inline_trace.ability_kinds);
    CHECK(skipped_trace.hardpoint_indices == inline_trace.hardpoint_indices);
    CHECK(skipped_trace.muzzles == inline_trace.muzzles);
    CHECK(skipped_trace.foot_plants == inline_trace.foot_plants);
    CHECK(skipped_trace.world_effects == inline_trace.world_effects);

    // 3. Minimized window: drain_without_draw drains pending events, preserves accumulated particle steps,
    //    and prevents replaying old bursts when drawing resumes.
    {
        render::SnapshotExchange ex;
        render::TransientEffectCursor cursor;
        std::shared_ptr<const render::SimSnapshot> prev;
        publish_tick(ex, prev, 0);
        (void)cursor.consume(ex, ex.acquire().event_cursor);
        (void)cursor.take_particle_steps();

        publish_tick(ex, prev, 1);
        publish_tick(ex, prev, 2);
        publish_tick(ex, prev, 3);
        const uint32_t drained_steps = cursor.drain_without_draw(ex);
        CHECK(drained_steps == 3);
        CHECK(ex.pending_event_count() == 0);
        CHECK(cursor.pending_particle_steps() == 3);

        // Resume drawing at tick 3: no stale transient bursts replayed, accumulated particle steps preserved!
        const auto p_res = ex.acquire();
        const auto c_res = cursor.consume(ex, p_res.event_cursor);
        CHECK(c_res.empty());
        CHECK(cursor.take_particle_steps() == 3);

        // Next tick 4 runs normally.
        publish_tick(ex, prev, 4);
        const auto p4 = ex.acquire();
        const auto c4 = cursor.consume(ex, p4.event_cursor);
        CHECK(c4.particle_steps == 1);
        CHECK(cursor.take_particle_steps() == 1);
    }
}
ALAMO_TEST_MAIN("alamo_render_sim_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    log::set_min_level(log::Level::Error);
    const std::string src_dir = ALAMO_RENDER_SOURCE_DIR;
    const bool do_syn = alamo::test::run_synthetic_part();
    const bool do_vk = alamo::test::run_vulkan_part();
    const bool do_retail = alamo::test::run_retail_part();
    if (do_syn) {
        test_math();
        test_buffer_interp();
        test_attitude();
        test_effects();
        test_damage_alt();
        test_placement_tilt();
#ifdef ALAMO_SIM_HAVE_BATTLES
        test_special_target_states();
        test_target_poses();
        test_battle_health();
        test_battle_turret();
#endif
        test_mode_models();
        test_billboards();
        test_ordered_transient_effects_04b();
        test_camera_aligned_billboards_follow_the_camera();
    }
    if (do_syn || do_vk) {
        std::string err;
        const fs::path dir = fs::temp_directory_path() / "alamo_render_sim_tests";
        std::error_code ec;
        remove_all_long(dir, ec);
        const auto world = render::make_synthetic_sim_world(path_to_utf8(dir), &err);
        CHECK(world != nullptr);
        if (world) {
            if (do_syn) {
                test_synthetic(*world);
                test_instances(*world);
#ifdef ALAMO_SIM_HAVE_BATTLES
                test_snapshot_fill(*world);
                test_published_snapshot_exchange(*world);          // #1905
                test_appearance_after_session_teardown(*world);    // #1906
#endif
                test_projectiles(*world);
            }
            if (do_vk) test_gpu(*world, src_dir);
        } else {
            std::printf("synthetic world: %s\n", err.c_str());
        }
    }
    if (do_retail) test_real_data();
    std::printf(g_fail ? "alamo_render_sim_tests: %d failure(s)\n" : "alamo_render_sim_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
