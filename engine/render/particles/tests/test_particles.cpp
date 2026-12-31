// alamo_render_particles_tests - R4 particle systems (no framework; non-zero exit on failure).
//   * proxy names: _ALTn / _LODn indices and the cut name (legacy docs/re/ANIM_PARTICLES.md B.3), texture directory stripping
//   * pool size (B.4) incl. the 5,003 cap and link multiplication; Particle Detail slot spread
//   * spawn timing vs sim ticks: d = 0.03 s per tick, rate / burst / initial delay / burst count / stop time / pre-warm,
//     back-filled event pre-ages, dropped spawns on a full pool, spawn-on-death / during-life links, release rules
//   * proxy attachment: stripping, alt filter, hidden mask, one-shot systems not recreated, owners released
//   * real data (ALAMO_FOC_DATA / ALAMO_EAW_DATA): every shipped particle file loads (FoC 179 files / 471 emitters,
//     EaW 409 / 1019) and the proxies of every shipped model resolve as in B.3
//   * GPU (skipped without a Vulkan 1.3 device): the synthetic systems simulated + drawn through Renderer::render's scene
//     hook (buckets 7 / 8), 0 validation messages, PNG logs/particles_synthetic.png; blend mode 11 (#313): the bump draw
//     against the CPU reference, PNG logs/particles_bump.png; weather fade (#1098): a weather cube away from the world
//     origin draws its particles unfaded; wind disturbance (#733): a record pushes a 0x31 + 0x44 emitter's particles
//     along its motion, the emitter without 0x44 stays put; #1374 reactive mask: a small additive dot that jumps every
//     frame keeps at least 80 % of its AA-off peak under TAA (and fades without the mask); mask 0 leaves TAA bit-identical;
//     #1957 indirect draws: instance counts are the live particles, one sort dispatch for every sorted emitter
//   * weather fade (#1098, particle_weather.hpp): distance, ramp and the faded channel per blend mode
//   * tail kite and spawn scale (#1375, particle_kite.hpp): the triangle's 2s base, k against the tail bound, 1 + r bounds
//   * blend mode 11 (PrimParticleBumpAlpha, particle_bump.hpp): draw modes, light constants, tangent frame, pixel maths
//   * sim (alamo_render_sim present): the synthetic sim map with particle proxies on every object, particles on vs off
//     -> identical per-tick CRC logs
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/assets/model.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"
#include "alamo/render/particles/particle_attach.hpp"
#include "alamo/render/particles/particle_bump.hpp"
#include "alamo/render/particles/particle_data.hpp"
#include "alamo/render/particles/particle_gpu.hpp"
#include "alamo/render/particles/particle_kite.hpp"
#include "alamo/render/particles/particle_sim.hpp"
#include "alamo/render/particles/particle_still.hpp"
#include "alamo/render/particles/particle_synthetic.hpp"
#include "alamo/render/particles/particle_weather.hpp"
#include "alamo/render/png.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/rhi/rhi.hpp"
#include "alamo/vfs/vfs.hpp"
#include "alamo/test/support.hpp"
#include "alamo/render/test/gpu.hpp"
#if defined(ALAMO_PARTICLES_HAVE_SIM)
#include "alamo/core/sim_crc.hpp"
#include "alamo/jobs/crc_recorder.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/render/particles/particle_sim_attach.hpp"
#include "alamo/render/sim_session.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/render/sim_view.hpp"
#endif

using namespace alamo;
using namespace alamo::render::particles;
namespace fs = std::filesystem;

using ::alamo::test::g_fail;

using ::alamo::test::env_or_empty;

static SystemPtr one(EmitterDef e, const char* name = "T", bool leave = false) {
    auto s = std::make_shared<SystemDef>();
    s->name = name;
    s->leave_particles = leave;
    s->emitters.push_back(std::move(e));
    finalize_system(*s);
    return s;
}

// ------------------------------------------------------------------------------------------ names, pools
static void test_names_pools() {
    ProxyName p = parse_proxy_name("P_EXPLOSION_MED01_ALT3");
    CHECK(p.base == "P_EXPLOSION_MED01" && p.alt == 3 && p.lod == -1);
    p = parse_proxy_name("p_engine_glow_lod1_alt12");
    CHECK(p.base == "P_ENGINE_GLOW" && p.alt == 12 && p.lod == 1);
    p = parse_proxy_name("P_SMOKE");
    CHECK(p.base == "P_SMOKE" && p.alt == -1 && p.lod == -1);
    p = parse_proxy_name("P_X_ALT");  // no digits: index -1, still cut
    CHECK(p.base == "P_X" && p.alt == -1);
    CHECK(texture_base_name("C:\\PROJECTS\\Art\\p_particle_master.tga") == "P_PARTICLE_MASTER.TGA");
    CHECK(texture_base_name("p_asteroids.dds") == "P_ASTEROIDS.DDS");
    // System cache key: upper + one trailing .ALO cut; the directory is kept and '/' is not rewritten.
    CHECK(system_key("p_smoke.alo") == "P_SMOKE" && system_key("P_SMOKE") == "P_SMOKE" && system_key(".alo") == ".ALO");
    CHECK(system_key("p_smoke.alo.alo") == "P_SMOKE.ALO");
    CHECK(system_key("Data\\Art\\Models\\p_smoke.ALO") == "DATA\\ART\\MODELS\\P_SMOKE");
    CHECK(system_key("fx/p_smoke.alo") == "FX/P_SMOKE");
    {
        // A path-qualified get() keeps its own key: it does not hit the entry of the bare name.
        ParticleLibrary lib;
        auto sys = std::make_shared<SystemDef>();
        sys->name = "SYN_KEY";
        lib.add(sys);
        CHECK(lib.get("syn_key.alo") == sys && lib.get("SYN_KEY") == sys);
        CHECK(!lib.get("Data\\Art\\Models\\SYN_KEY.ALO") && lib.stats().missing == 1);
    }

    EmitterDef e = basic_emitter(100, 2.0f);
    CHECK(emitter_pool(e) == 200);           // rate x lifetime
    e.particles_per_second = 3000;
    e.lifetime = 30.0f;
    CHECK(emitter_pool(e) == kPoolCap);      // capped at 5,003
    e = basic_emitter(1, 0.25f);             // interval 1 s > lifetime: one event's worth
    CHECK(emitter_pool(e) == 1);
    e.use_bursts = true;
    e.particles_per_burst = 10;
    e.burst_delay = 0.5f;
    e.lifetime = 1.0f;
    CHECK(emitter_pool(e) == 20);            // 10 / 0.5 x 1
    e.burst_delay = 4.0f;
    CHECK(emitter_pool(e) == 10);            // interval > lifetime: one burst
    // Links: the child's pool x the parent's pool.
    auto s = std::make_shared<SystemDef>();
    EmitterDef par = basic_emitter(10, 1.0f), ch = basic_emitter(5, 1.0f);
    par.spawn_during_life = 1;
    s->emitters = {par, ch};
    finalize_system(*s);
    CHECK(s->emitters[1].parent == 0 && !s->emitters[1].parent_on_death && s->emitters[1].pool == 50);
    // Particle Detail spread: a fixed RNG-free subset of ceil(detail x pool) slots.
    CHECK(detail_active_count(100, 0.5f, 1.0f) == 50 && detail_active_count(100, 1.0f, 0.25f) == 25 && detail_active_count(7, 0.5f, 1.0f) == 4);
    uint32_t n = 0;
    for (uint32_t i = 0; i < 100; ++i) n += detail_slot_active(i, 100, 50) ? 1u : 0u;
    CHECK(n == 50);
    CHECK(ParticleWorld::tick_delta(1) == 0.03f && ParticleWorld::tick_delta(0) == 0.0f && ParticleWorld::tick_delta(1000) == 1.0f);
}

// ------------------------------------------------------------------------------------------ spawn timing
static uint64_t spawned(const ParticleWorld& w, ParticleWorld::Handle h, size_t e = 0) {
    const SystemState* s = w.system(h);
    return s ? s->emitters[e].spawned : 0;
}
static uint32_t live(const ParticleWorld& w, ParticleWorld::Handle h, size_t e = 0) {
    const SystemState* s = w.system(h);
    return s ? s->emitters[e].live : 0;
}

static void test_timing() {
    const float d = ParticleWorld::tick_delta(1);
    {   // Rate mode, 10 / s: events at 0, 0.1, 0.2, ... (the first at emitter time 0), counted per tick.
        ParticleWorld w(1u << 16);
        w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        const auto h = w.create(one(basic_emitter(10, 1.0f)), {});
        float age = 0.0f;
        bool ok = true;
        uint64_t expect = 0;
        const double interval = static_cast<double>(1.0f / 10.0f);
        for (int t = 1; t <= 200; ++t) {
            w.update(d);
            age += d;
            expect = 0;
            while (interval * static_cast<double>(expect) <= static_cast<double>(age)) ++expect;
            ok = ok && spawned(w, h) + w.system(h)->emitters[0].dropped == expect;  // exact-size pool: a death one update late drops
        }
        CHECK(ok && expect >= 60);
        CHECK(live(w, h) == 10);  // steady state = rate x lifetime = the pool
        w.update(0.0f);           // paused: nothing happens
        CHECK(spawned(w, h) + w.system(h)->emitters[0].dropped == expect);
    }
    {   // Bursts: 5 every 0.5 s, burst count 3, initial delay 0.2 -> nothing before 0.2 s, 15 in total, then the system
        // dies once its particles are dead.
        EmitterDef e = basic_emitter(0, 0.4f);
        e.use_bursts = true;
        e.particles_per_burst = 5;
        e.burst_delay = 0.5f;
        e.burst_count = 3;
        e.initial_delay = 0.2f;
        ParticleWorld w(1u << 16);
        w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        const auto h = w.create(one(e), {});
        for (int t = 0; t < 6; ++t) w.update(d);  // 0.18 s
        CHECK(spawned(w, h) == 0);
        w.update(d);  // 0.21 s
        CHECK(spawned(w, h) == 5 && live(w, h) == 5);
        for (int t = 0; t < 60; ++t) w.update(d);
        CHECK(!w.valid(h));  // three bursts, all dead: killed itself
        CHECK(w.stats().spawned == 15);
    }
    {   // Back-filling: one 0.55 s update of a 10 / s emitter spawns 6 particles pre-aged 0.55, 0.45, ... 0.05.
        ParticleWorld w(1u << 16);
        w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        w.set_record_packets(true);
        const auto h = w.create(one(basic_emitter(10, 1.0f)), {});
        w.update(0.55f);
        const std::vector<UpdatePacket> pk = w.take_packets();
        CHECK(spawned(w, h) == 6);
        bool ok = !pk.empty() && pk.back().spawns.size() == 6;
        if (ok) {
            const std::vector<SpawnRecord>& sp = pk.back().spawns;
            for (size_t i = 0; i < sp.size(); ++i) ok = ok && std::fabs(sp[i].pre_age - (0.55f - 0.1f * static_cast<float>(i))) < 1e-5f;
            ok = ok && sp.front().lerp == 0.0f && sp.back().lerp > 0.9f;  // interpolated emitter transform
        }
        CHECK(ok);
        CHECK(pk.front().clears.size() == 1 && pk.front().clears[0].count == 10);  // the new range is cleared first
    }
    {   // Stop time 0.25 s: events at 0, 0.1, 0.2 only.
        EmitterDef e = basic_emitter(10, 1.0f);
        e.stop_time = 0.25f;
        ParticleWorld w(1u << 16);
        w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        const auto h = w.create(one(e), {});
        for (int t = 0; t < 20; ++t) w.update(d);
        CHECK(spawned(w, h) == 3);
    }
    {   // Pre-warm (skip 1 s): the first update steps 0.1 s until age > 1 (11 steps) + d; events older than the
        // lifetime (0.5 s) are skipped, so only the last ones exist.
        EmitterDef e = basic_emitter(10, 0.5f);
        e.skip_time = 1.0f;
        ParticleWorld w(1u << 16);
        w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        const auto h = w.create(one(e), {});
        w.update(d);
        CHECK(live(w, h) == 5 || live(w, h) == 6);
        CHECK(spawned(w, h) == live(w, h));
    }
    {   // Pool cap and dropped spawns: 3000 / s x 30 s -> 5,003 slots; a full pool drops.
        EmitterDef e = basic_emitter(3000, 30.0f);
        ParticleWorld w(1u << 16);
        w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        const auto h = w.create(one(e), {});
        for (int t = 0; t < 70; ++t) w.update(d);
        const SystemState* s = w.system(h);
        CHECK(s && s->emitters[0].pool == kPoolCap && s->emitters[0].live == kPoolCap && s->emitters[0].dropped > 0);
    }
    {   // Particle Detail 0.5: only half the slots take particles.
        ParticleWorld w(1u << 16);
        w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        w.set_detail(0.5f);
        const auto h = w.create(one(basic_emitter(100, 1.0f)), {});
        for (int t = 0; t < 100; ++t) w.update(d);
        CHECK(live(w, h) == 50);
        w.set_detail(1.0f);
        for (int t = 0; t < 100; ++t) w.update(d);
        CHECK(live(w, h) >= 99);
    }
    {   // Links: 8 shells (0.6 s) -> each death starts one 12-particle POP burst; each live shell runs a TRAIL.
        const std::vector<SystemPtr> syn = synthetic_systems();
        SystemPtr chain;
        for (const SystemPtr& s : syn)
            if (s->name == "SYN_CHAIN") chain = s;
        CHECK(chain && chain->emitters[1].parent == 0 && chain->emitters[1].parent_on_death && chain->emitters[2].parent == 0);
        ParticleWorld w(1u << 18);
        w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        const auto h = w.create(chain, {});
        for (int t = 0; t < 30; ++t) w.update(d);  // 0.9 s: shells died at 0.6 s
        CHECK(spawned(w, h, 0) == 8 && spawned(w, h, 1) == 96 && spawned(w, h, 2) > 8);
        // Leave particles: released systems stop spawning and live out their particles.
        w.release(h);
        CHECK(w.valid(h));
        const uint64_t before = spawned(w, h, 0);
        for (int t = 0; t < 60; ++t) w.update(d);
        CHECK(!w.valid(h) && before == 8);
    }
    {   // No leave-particles flag: released = removed at once; its range is reusable.
        ParticleWorld w(64);
        w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        const auto a = w.create(one(basic_emitter(10, 3.0f)), {});  // pool 30
        const auto b = w.create(one(basic_emitter(10, 3.0f)), {});  // pool 30
        const auto c = w.create(one(basic_emitter(10, 3.0f)), {});  // no room: 4 left
        CHECK(w.system(c)->emitters[0].base == UINT32_MAX && w.stats().pool_exhausted == 1);
        w.release(a);
        CHECK(!w.valid(a) && w.valid(b));
        const auto e2 = w.create(one(basic_emitter(10, 3.0f)), {});
        CHECK(w.system(e2)->emitters[0].base == 0);
    }
}

// The systems of an update step in parallel (set_parallel): the packets and the world equal the one-thread update's,
// whatever order the workers take the chunks in. Systems that finish mid-run free their slots in the same order.
static void test_parallel_update() {
    const float d = ParticleWorld::tick_delta(1);
    const auto run = [&](bool parallel) {
        ParticleWorld w(1u << 16);
        w.set_throttle(false);
        w.set_record_packets(true);
        if (parallel)  // chunks of `grain` taken last first: a schedule no real pool is more adversarial than
            w.set_parallel([](uint32_t count, uint32_t grain, const RangeFn& fn) {
                grain = grain ? grain : 1u;
                for (uint32_t b = (count - 1) / grain * grain + grain; b > 0;) {
                    b -= grain;
                    fn(b, std::min(count, b + grain));
                }
            });
        std::vector<UpdatePacket> all;
        for (int t = 0; t < 40; ++t) {
            if (t < 20) {
                EmitterDef e = basic_emitter(15u + static_cast<uint32_t>(t), 0.4f);
                e.random_lifetime = 0.5f;
                e.stop_time = 0.3f + 0.05f * static_cast<float>(t % 5);  // finishes, frees, the slot is reused
                w.create(one(e), {});
            }
            w.update(d);
            for (UpdatePacket& p : w.take_packets()) all.push_back(std::move(p));
        }
        return std::make_pair(std::move(all), w.stats());
    };
    const auto [serial, s_stats] = run(false);
    const auto [par, p_stats] = run(true);
    bool same = serial.size() == par.size() && s_stats.spawned == p_stats.spawned && s_stats.systems == p_stats.systems;
    size_t spawns = 0;
    for (size_t i = 0; same && i < serial.size(); ++i) {
        same = serial[i].emitters.size() == par[i].emitters.size() && serial[i].spawns.size() == par[i].spawns.size();
        for (size_t k = 0; same && k < serial[i].emitters.size(); ++k) same = serial[i].emitters[k].base == par[i].emitters[k].base;
        for (size_t k = 0; same && k < serial[i].spawns.size(); ++k)
            same = std::memcmp(&serial[i].spawns[k], &par[i].spawns[k], sizeof(SpawnRecord)) == 0;
        spawns += serial[i].spawns.size();
    }
    CHECK(same && spawns > 100);
    std::printf("parallel update: %zu packets, %zu spawns, identical\n", serial.size(), spawns);
}

// ------------------------------------------------------------------------------------------ R4 throttle / scalars
// STRATEGIC_GAPS §6.2: the throttle global is statically 1. An undrawn system (updated before) gathers d and steps once
// >= 0.1 s gathered (4 ticks of 0.03 s: 0.12 s), with that d; a drawn one steps every update. The scalar setter springs
// the emission / detail / colour values toward their targets (s = 0 snaps).
static void test_throttle() {
    const float d = ParticleWorld::tick_delta(1);
    ParticleWorld w(1u << 16);
    CHECK(w.throttle());  // on by default (the original's initialised data)
    w.set_record_packets(true);
    const auto hidden = w.create(one(basic_emitter(10, 1.0f)), {});
    const auto drawn = w.create(one(basic_emitter(10, 1.0f)), {});
    const uint32_t drawn_index = static_cast<uint32_t>(drawn & 0xFFFFFFFFu);
    uint32_t hidden_steps = 0, drawn_steps = 0;
    float hidden_d = 0.0f, drawn_d = 0.0f;
    for (int t = 0; t < 12; ++t) {
        w.mark_drawn(drawn_index);  // the renderer submitted it last frame
        w.update(d);
        for (const UpdatePacket& p : w.take_packets())
            for (const PacketEmitter& e : p.emitters) {
                const bool is_hidden = e.base == w.system(hidden)->emitters[0].base;
                (is_hidden ? hidden_steps : drawn_steps) += 1;
                (is_hidden ? hidden_d : drawn_d) += e.d;
            }
    }
    // Hidden: the first update (never updated before), then every 4th tick (0.12 s gathered): ticks 1, 5, 9.
    CHECK(drawn_steps == 12 && hidden_steps == 3);
    CHECK(std::fabs(drawn_d - 12 * d) < 1e-5f && std::fabs(hidden_d - 9 * d) < 1e-5f);
    // Event back-filling keeps the spawn count: the hidden system spawned what it would have by its last step.
    CHECK(w.stats().throttled == 9 && w.stats().system_steps == 15);
    // Off (tests / tools): every system steps every update.
    w.set_throttle(false);
    w.update(d);
    uint32_t n = 0;
    for (const UpdatePacket& p : w.take_packets()) n += static_cast<uint32_t>(p.emitters.size());
    CHECK(n == 2);
    // Scalars: emission snapped to 0 -> nothing spawns; smoothed colour moves toward the target over updates.
    ParticleWorld v(1u << 16);
    v.set_throttle(false);
    const auto h = v.create(one(basic_emitter(10, 1.0f)), {});
    const float zero = 0.0f;
    v.set_scalar(h, SystemScalar::Emission, std::span<const float>(&zero, 1), 0.0f);
    for (int t = 0; t < 10; ++t) v.update(d);
    CHECK(v.system(h)->emitters[0].spawned == 0 && v.system(h)->emission_scale == 0.0f);
    const float red[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    v.set_scalar(h, SystemScalar::Color, red, 0.5f);
    v.update(d);
    const float g1 = v.system(h)->color[1];
    for (int t = 0; t < 400; ++t) v.update(d);
    CHECK(g1 < 1.0f && g1 > 0.9f && v.system(h)->color[1] == 0.0f && v.system(h)->color[0] == 1.0f);
    // Detail 0.5 snapped: half the slots active (re-evaluated at once).
    const float half = 0.5f;
    v.set_scalar(h, SystemScalar::Detail, std::span<const float>(&half, 1), 0.0f);
    CHECK(v.system(h)->emitters[0].active == 5);
}

// ------------------------------------------------------------------------------------------ attachment
static render::GpuModel fake_model(std::shared_ptr<assets::ModelAsset>& asset, const std::vector<std::pair<std::string, bool>>& proxies) {
    asset = std::make_shared<assets::ModelAsset>();
    asset->name = "FAKE";
    asset->skeleton.names = {"ROOT", "B1"};
    asset->skeleton.parents = {-1, 0};
    asset->skeleton.visible = {1, 1};
    asset->skeleton.billboard_mode = {0, 0};
    assets::Mat3x4 b1;
    b1.m[0][3] = 10.0f;
    asset->skeleton.bind_local = {assets::Mat3x4{}, b1};
    asset->skeleton.finalize();
    assets::MeshInfo mi;
    mi.name = "HULL";
    asset->meshes.push_back(mi);
    for (const auto& [n, hidden] : proxies) asset->proxies.push_back({n, 1, hidden});
    render::GpuModel m;
    m.uid = 77;
    m.asset = asset;
    return m;
}

// vis1 t04 (legacy docs/re/WEATHER_VISUALS.md §6): spawn sources 1 / 2 / 3 place particles on the proxy's parent mesh.
static void test_spawn_sources() {
    auto asset = std::make_shared<assets::ModelAsset>();
    asset->name = "MESHY";
    asset->skeleton.names = {"ROOT", "B1"};
    asset->skeleton.parents = {-1, 0};
    asset->skeleton.visible = {1, 1};
    asset->skeleton.billboard_mode = {0, 0};
    assets::Mat3x4 b1;
    b1.m[2][3] = 30.0f;
    asset->skeleton.bind_local = {assets::Mat3x4{}, b1};
    asset->skeleton.finalize();
    assets::MeshInfo mi;
    mi.name = "HULL";
    mi.attach_bone = 0;
    mi.first_submesh = 0;
    mi.submesh_count = 1;
    asset->meshes.push_back(mi);
    assets::Submesh sm;
    sm.layout = assets::VertexLayout::Static;
    sm.vertex_count = 3;
    sm.vertices.resize(3 * 64);
    const float vx[3][3] = {{0, 0, 0}, {4, 0, 0}, {0, 4, 0}};
    for (int k = 0; k < 3; ++k) std::memcpy(sm.vertices.data() + k * 64, vx[k], 12);
    const uint16_t idx[3] = {0, 1, 2};
    sm.index_type = assets::IndexType::U16;
    sm.index_count = 3;
    sm.indices.resize(sizeof idx);
    std::memcpy(sm.indices.data(), idx, sizeof idx);
    asset->submeshes.push_back(sm);
    asset->proxies.push_back({"SYN_MESH", 1, false});
    CHECK(ProxyAttachments::parent_mesh(*asset, 0) == nullptr);  // a proxy on the root bone has no parent mesh
    uint32_t sub = 99;
    const SpawnMeshPtr pm = ProxyAttachments::parent_mesh(*asset, 1, &sub);
    CHECK(pm && sub == 0 && pm->positions.size() == 3 && pm->indices.size() == 3 && pm->positions[1].x == 4.0f);

    auto def = std::make_shared<SystemDef>();
    def->name = "SYN_MESH";
    for (uint32_t src = 1; src <= 3; ++src) {
        EmitterDef e = basic_emitter(30, 2.0f, 2.0f);
        e.spawn_source = src;
        e.mesh_normal_offset = 2.0f;
        def->emitters.push_back(e);
    }
    finalize_system(*def);
    ParticleLibrary lib;
    lib.add(def);
    ParticleWorld w(1u << 18);
    w.set_throttle(false);
    w.set_record_packets(true);
    ProxyAttachments at(w, lib);
    render::GpuModel m;
    m.uid = 91;
    m.asset = asset;
    render::Instance in;
    in.model = &m;
    in.transform.m[0][3] = 100.0f;  // the mesh is on the root bone: vertex space = the owner transform
    at.begin();
    at.sync(1, in);
    at.end();
    uint32_t pool3 = 0;
    w.for_each([&](uint32_t, const SystemState& s) {
        CHECK(s.mesh != nullptr && s.emitters.size() == 3);
        if (s.emitters.size() == 3) pool3 = s.emitters[2].pool;
    });
    CHECK(pool3 == def->emitters[2].pool * 3u);
    for (int t = 0; t < 30; ++t) w.update(ParticleWorld::tick_delta(1));
    const std::vector<UpdatePacket> pk = w.take_packets();
    uint32_t n[4] = {}, ok[4] = {}, flagged = 0;
    for (const UpdatePacket& p : pk)
        for (const SpawnRecord& r : p.spawns) {
            const uint32_t src = p.emitters[r.emitter].def->spawn_source;
            flagged += (r.flags & kSpawnMeshPoint) != 0 ? 1u : 0u;
            const float x = r.point[0] - 100.0f, y = r.point[1], z = r.point[2];
            ++n[src];
            bool good = false;
            if (src == 1)  // a vertex; (4,0,0) and (0,4,0) pushed 1 unit outward along their own direction
                good = z == 0.0f && ((x == 0.0f && y == 0.0f) || (std::fabs(x - 5.0f) < 1e-4f && y == 0.0f) || (x == 0.0f && std::fabs(y - 5.0f) < 1e-4f));
            else if (src == 2)  // inside the triangle, 1 unit up its normal
                good = std::fabs(z - 1.0f) < 1e-4f && x >= -1e-4f && y >= -1e-4f && x + y <= 4.0f + 1e-4f;
            else  // exactly a vertex, no offset
                good = z == 0.0f && ((x == 0.0f && y == 0.0f) || (x == 4.0f && y == 0.0f) || (x == 0.0f && y == 4.0f));
            ok[src] += good ? 1u : 0u;
        }
    std::printf("spawn sources: %u / %u / %u spawns on the mesh (sources 1 / 2 / 3)\n", n[1], n[2], n[3]);
    CHECK(n[1] > 5 && n[2] > 5 && n[3] >= 3 * n[1] - 3 && ok[1] == n[1] && ok[2] == n[2] && ok[3] == n[3]);
    CHECK(flagged == n[1] + n[2] + n[3]);
}

static void test_attach() {
    ParticleLibrary lib;
    for (const SystemPtr& s : synthetic_systems()) lib.add(s);
    ParticleWorld w(1u << 18);
    w.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
    ProxyAttachments at(w, lib);
    std::shared_ptr<assets::ModelAsset> asset;
    render::GpuModel m = fake_model(asset, {{"SYN_FIRE", false}, {"SYN_SMOKE_ALT1", false}, {"SYN_SPARKS_ALT0", false},
                                            {"LENSFLARE0", false}, {"SYN_HEAT", true}});
    render::Instance in;
    in.model = &m;
    in.transform.m[0][3] = 100.0f;
    {
        // static_key = FNV-1a 64 (offset basis ^ salt) over the model uid then the transform bytes, | 1 (the
        // hand-rolled loop it replaced, kept here as the reference so the keys do not change).
        uint64_t h = 0xcbf29ce484222325ull ^ 77u;
        auto mix = [&](const void* p, size_t n) {
            const auto* b = static_cast<const uint8_t*>(p);
            for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001b3ull;
        };
        const uint64_t uid = m.uid;
        mix(&uid, sizeof uid);
        mix(&in.transform, sizeof in.transform);
        CHECK(ProxyAttachments::static_key(in, 77u) == (h | 1ull));
    }
    at.begin();
    at.sync(5, in);
    at.end();
    CHECK(at.stats().particle_proxies == 4 && at.stats().unresolved == 1 && at.stats().stripped == 2);
    CHECK(at.stats().hidden == 2);  // SYN_SMOKE_ALT1 (alt 0 current) and SYN_HEAT (ALO hidden flag)
    uint32_t visible = 0, systems = 0;
    float x = 0;
    w.for_each([&](uint32_t, const SystemState& s) {
        ++systems;
        visible += s.visible ? 1u : 0u;
        x = s.cur.translation().x;
    });
    CHECK(systems == 4 && visible == 2 && x == 110.0f);  // owner x bone B1 (+10)
    // #76 t01: a per-proxy colour (the engine glow tint) goes to that proxy's system as the RGBA scalar (0x265a60 ->
    // 0x173220 index 4, (v, v, v, v)) with its smoothing; < 0 leaves the system alone.
    {
        const std::vector<float> tint = {0.5f, -1.0f, -1.0f, -1.0f, -1.0f};
        in.proxy_color = tint;
        in.proxy_color_seconds = 0.25f;
        at.begin();
        at.sync(5, in);
        at.end();
        std::vector<float> targets, rates;
        w.for_each([&](uint32_t, const SystemState& s) {
            targets.push_back(s.color_spring[0].target);
            rates.push_back(s.color_spring[3].rate);
            CHECK(s.color_spring[0].target == s.color_spring[3].target);
        });
        CHECK(targets.size() == 4 && targets[0] == 0.5f && targets[1] == 1.0f && targets[2] == 1.0f && targets[3] == 1.0f);
        CHECK(rates.size() == 4 && rates[0] == 4.0f);  // rate = 1 / seconds
        in.proxy_color = {};
        in.proxy_color_seconds = 0.0f;
    }
    // Hardpoint-style mask over meshes + proxies: proxy 0 hidden by its sub-object bit.
    const std::vector<uint8_t> mask = {0, 1, 0, 0, 0, 0};
    in.mesh_hidden = mask;
    at.begin();
    at.sync(5, in);
    at.end();
    CHECK(at.stats().hidden == 2);  // proxy 0 now hidden, proxy 4 (index 5) visible by the mask
    // The owner leaves: its systems are released (SYN_* have no leave-particles flag: removed).
    at.begin();
    at.end();
    systems = 0;
    w.for_each([&](uint32_t, const SystemState&) { ++systems; });
    CHECK(at.owners() == 0 && systems == 0);
    // One-shot systems are not recreated while the owner stays.
    EmitterDef b = basic_emitter(0, 0.1f);
    b.use_bursts = true;
    b.particles_per_burst = 3;
    b.burst_delay = 1.0f;
    b.burst_count = 1;
    lib.add(one(b, "ONE_SHOT"));
    std::shared_ptr<assets::ModelAsset> a2;
    render::GpuModel m2 = fake_model(a2, {{"ONE_SHOT", false}});
    m2.uid = 78;
    in.model = &m2;
    in.mesh_hidden = {};
    for (int f = 0; f < 20; ++f) {
        at.begin();
        at.sync(9, in);
        at.end();
        w.update(0.03f);
    }
    CHECK(at.stats().finished == 1 && w.stats().spawned == 3);
    // A particle-file owner (sim PARTICLE object): one system per key, moved with the owner, released when it leaves.
    at.clear();
    assets::Mat3x4 t;
    for (int f = 0; f < 3; ++f) {
        t.m[2][3] = static_cast<float>(f);
        at.begin();
        at.sync_effect(1234, lib.get("syn_smoke"), t, 0.5f);
        at.end();
    }
    systems = 0;
    float z = -1.0f, fade = 0.0f;
    w.for_each([&](uint32_t, const SystemState& s) {
        ++systems;
        z = s.cur.translation().z;
        fade = s.fade;
    });
    CHECK(systems == 1 && z == 2.0f && fade == 0.5f && at.stats().systems == 1);
    // Galactic corruption scalars (GRC 4.5): snapped colour RGBA / emission / detail; unknown keys ignored.
    at.set_effect_scalars(1234, 0.65f, 0.5f, 0.75f);
    at.set_effect_scalars(999, 0.1f, 0.1f, 0.1f);
    float col[4] = {0, 0, 0, 0}, emis = 0.0f, det = 0.0f;
    w.for_each([&](uint32_t, const SystemState& s) {
        std::copy(std::begin(s.color), std::end(s.color), col);
        emis = s.emission_scale;
        det = s.detail_scale;
    });
    CHECK(col[0] == 0.65f && col[3] == 0.65f && emis == 0.5f && det == 0.75f);
    // #1215 the corruption line override (0x172df0): kind-5 radius / length / fraction on the system; unknown keys ignored.
    w.for_each([&](uint32_t, const SystemState& s) { CHECK(!s.line_shape); });
    at.set_effect_line_shape(1234, 12.5f, 24.0f, 0.3f);
    at.set_effect_line_shape(999, 1.0f, 1.0f, 1.0f);
    w.for_each([&](uint32_t, const SystemState& s) {
        CHECK(s.line_shape && s.line[0] == 12.5f && s.line[1] == 24.0f && s.line[2] == 0.3f);
    });
    at.begin();
    at.end();
    systems = 0;
    w.for_each([&](uint32_t, const SystemState&) { ++systems; });
    CHECK(systems == 0);
}

// #1215 spawn shape kind 5 (retail sampler 0x1a5260 case 5): a tube along local +Z over [0, L], radius (2s - 1)^2 R,
// grown from both ends: s in [0, f/2] or [1 - f/2, 1]; the surface flag puts the points on the profile.
static void test_shape_kind5() {
    const float R = 12.5f, L = 24.0f;
    uint32_t seed = 7;
    auto u01 = [&] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f;
    };
    for (const float f : {0.0f, 0.3f, 1.0f})
        for (const bool surface : {false, true})
            for (int i = 0; i < 2000; ++i) {
                const float u[4] = {u01(), u01(), u01(), u01()};
                const std::array<float, 3> p = shape_kind5_sample(R, L, f, surface, u);
                const float s = p[2] / L;
                CHECK(s >= -1e-5f && s <= 1.0f + 1e-5f);
                CHECK(s <= f * 0.5f + 1e-5f || s >= 1.0f - f * 0.5f - 1e-5f);
                const float r = std::sqrt(p[0] * p[0] + p[1] * p[1]);
                const float rmax = (2.0f * s - 1.0f) * (2.0f * s - 1.0f) * R;
                CHECK(r <= rmax + 1e-3f);
                if (surface) CHECK(std::abs(r - rmax) < 1e-3f);
            }
    // Exact draws: angle 0 -> +Y; u1 = 1, f = 1 -> s = 0.5 (the pinched middle) or 1 - 0.5; u2 < 0.5 flips to 1 - s.
    const float a[4] = {0.0f, 0.5f, 0.75f, 0.5f};  // s = 0.25, no flip, half the radius
    const std::array<float, 3> p = shape_kind5_sample(R, L, 1.0f, false, a);
    CHECK(std::abs(p[0]) < 1e-5f && std::abs(p[1] - 0.5f * 0.25f * R) < 1e-4f && std::abs(p[2] - 0.25f * L) < 1e-4f);
    const float b[4] = {0.0f, 0.5f, 0.25f, 0.5f};  // flipped: s = 0.75
    CHECK(std::abs(shape_kind5_sample(R, L, 1.0f, false, b)[2] - 0.75f * L) < 1e-4f);
    // Culling reach as kind 4: sqrt(R^2 + L^2).
    Shape sh;
    sh.kind = 5;
    sh.cylinder_radius = 3.0f;
    sh.cylinder_height = 4.0f;
    CHECK(std::abs(sh.extent() - 5.0f) < 1e-5f);
}

// ------------------------------------------------------------------------------------------ real data
static void scan_corpus(const char* what, const std::string& root, bool eaw, uint32_t want_files, uint32_t want_emitters) {
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    cfg.eaw_root = std::string();  // this corpus only
    std::string err;
    auto v = vfs::Vfs::create(cfg, &err);
    CHECK(v != nullptr);
    if (!v) return;
    const std::vector<std::string> alos = v->list("Data\\Art\\Models\\*.alo");
    uint32_t files = 0, emitters = 0, failed = 0, heat = 0, sorted = 0, linked = 0, capped = 0, maxpool = 0;
    uint32_t blend[16] = {}, bump_named = 0;
    ParticleLibrary lib(v.get());
    std::vector<std::string> models;
    for (const std::string& a : alos) {
        std::vector<uint8_t> b;
        if (!v->read(a, b)) continue;
        if (!is_particle_file(b)) {
            models.push_back(a);
            continue;
        }
        SystemDef s;
        if (!load_system(b, a, s, &err)) {
            ++failed;
            std::printf("  %s: %s\n", a.c_str(), err.c_str());
            continue;
        }
        ++files;
        for (const EmitterDef& e : s.emitters) {
            ++emitters;
            ++blend[std::min<uint32_t>(e.blend_mode, 15)];
            bump_named += e.blend_mode == 11 && !e.bump_texture.empty() ? 1u : 0u;  // #313: the 0x45 normal map
            heat += e.heat ? 1u : 0u;
            sorted += e.sorted() ? 1u : 0u;
            linked += e.parent >= 0 ? 1u : 0u;
            capped += e.pool == kPoolCap ? 1u : 0u;
            maxpool = std::max(maxpool, e.pool);
            CHECK(e.color_texture.find('\\') == std::string::npos);
        }
    }
    std::printf("%s: %u particle files, %u emitters (%u failed); blend 1:%u 2:%u 11:%u, heat %u, sorted %u, linked %u, "
                "pool max %u (%u capped)\n",
                what, files, emitters, failed, blend[1], blend[2], blend[11], heat, sorted, linked, maxpool, capped);
    CHECK(files == want_files && emitters == want_emitters && failed == 0);
    std::printf("%s: blend 11 emitters naming a bump texture: %u of %u\n", what, bump_named, blend[11]);
    CHECK(bump_named == blend[11] && (eaw ? blend[11] == 21 : blend[11] == 0));
    // Proxies of every model (B.3): exact name, after _ALT / _LOD stripping, or nothing.
    uint32_t proxies = 0, exact = 0, stripped = 0, none = 0;
    for (const std::string& mp : models) {
        std::vector<uint8_t> b;
        assets::ModelAsset m;
        if (!v->read(mp, b) || !assets::build_model(b, mp, m)) continue;
        for (const assets::Proxy& p : m.proxies) {
            ++proxies;
            if (lib.get(ascii_upper(p.name))) ++exact;
            else if (lib.get(parse_proxy_name(p.name).base)) ++stripped;
            else ++none;
        }
    }
    std::printf("%s: %u proxies in %zu models: %u name a particle file, %u only after stripping _ALT/_LOD, %u nothing\n", what,
                proxies, models.size(), exact, stripped, none);
    CHECK(proxies > 0 && stripped > 0);
    (void)eaw;
}

// #1328 track tables: 32 samples at i / 32 (0x16fc60 [H]); mode 0 linear, 1 cosine ease, 2 step (0x170b20 [H]).
static void test_track_resample() {
    TrackTable lin = resample_track(0.0f, 1.0f, 0, {}, false);
    CHECK(lin.v[0] == 0.0f && std::abs(lin.v[16] - 0.5f) < 1e-6f && std::abs(lin.v[31] - 31.0f / 32.0f) < 1e-6f);
    const TrackTable ease = resample_track(0.0f, 1.0f, 1, {}, false);
    CHECK(ease.interpolation == 1 && std::abs(ease.v[16] - 0.5f) < 1e-6f);
    CHECK(std::abs(ease.v[8] - 0.5f * (1.0f - std::cos(3.14159265f * 0.25f))) < 1e-5f && ease.v[8] < lin.v[8]);
    const TrackTable step = resample_track(0.0f, 1.0f, 2, {}, false);
    CHECK(step.v[0] == 0.0f && step.v[31] == 0.0f);
    // A key at 50 %: the ease runs per segment; byte tracks are scaled to 0..1.
    const TrackKeyPoint mid[1] = {{0.5f, 255.0f}};
    const TrackTable bt = resample_track(0.0f, 0.0f, 1, mid, true);
    CHECK(std::abs(bt.v[16] - 1.0f) < 1e-6f && std::abs(bt.v[8] - 0.5f) < 1e-5f && std::abs(bt.v[24] - 0.5f) < 1e-5f);
    std::printf("track resample: linear v[8] %.4f, cosine v[8] %.4f\n", static_cast<double>(lin.v[8]), static_cast<double>(ease.v[8]));
}

static void test_real_data() {
    const std::string foc = env_or_empty("ALAMO_FOC_DATA"), eaw = env_or_empty("ALAMO_EAW_DATA");
    if (foc.empty() && eaw.empty()) {
        std::printf("real data: ALAMO_FOC_DATA / ALAMO_EAW_DATA not set, skipped\n");
        return;
    }
    if (!foc.empty()) scan_corpus("FoC", foc, false, 179, 471);
    if (!eaw.empty()) scan_corpus("EaW", eaw, true, 409, 1019);
    if (foc.empty()) return;
    // The game's view (FoC with the EaW fallback mounted): every model the VFS lists, proxies resolved as at load.
    vfs::VfsConfig cfg;
    cfg.foc_root = foc;
    std::string err;
    auto v = vfs::Vfs::create(cfg, &err);
    CHECK(v != nullptr);
    if (!v) return;
    ParticleLibrary lib(v.get());
    uint32_t models = 0, proxies = 0, exact = 0, stripped = 0, none = 0;
    for (const std::string& a : v->list("Data\\Art\\Models\\*.alo")) {
        std::vector<uint8_t> b;
        assets::ModelAsset m;
        if (!v->read(a, b) || is_particle_file(b) || !assets::build_model(b, a, m)) continue;
        ++models;
        for (const assets::Proxy& p : m.proxies) {
            ++proxies;
            if (lib.get(p.name)) ++exact;
            else if (lib.get(parse_proxy_name(p.name).base)) ++stripped;
            else ++none;
        }
    }
    const ParticleLibrary::Stats ls = lib.stats();
    std::printf("FoC+EaW: %u proxies in %u models: %u name a particle file, %u only after stripping, %u nothing "
                "(library: %u loaded, %u missing, %u not particle)\n",
                proxies, models, exact, stripped, none, ls.loaded, ls.missing, ls.not_particle);
    // legacy docs/re/ANIM_PARTICLES.md B.3: 5,685 proxies, 2,206 resolve only after stripping (3,345 exact / 134 nothing there; this
    // scan finds 3,347 / 132: two names resolve as written here).
    CHECK(proxies == 5685 && stripped == 2206 && exact + none == 3479);
    // #1061: the rain scenarios' emitter (WeatherScenarios.xml Rain_Random / Rain_Constant, emitter_name p_rain_med00.alo)
    // is a weather system: it shows nothing at intensity 0 (a CLEAR phase), rains once the intensity rises, and draws
    // around the camera.
    // #1098: the snow scenarios' emitter (Snow_Random / Snow_Constant, emitter_name P_SnowSleet.alo; Assault on Hoth's
    // three environments all name Snow_Random) is one additive weather emitter of 2,000 flakes in a 400 cube 400 ahead of the
    // eye, with fade 0 / 300. Retail's fade (0x168ac0) leaves every flake of a cube away from the world origin unfaded; the
    // old port rule (1 - distance from the eye / 300) hid every flake further than 300 from the eye.
    const SystemPtr snow = lib.get("P_SNOWSLEET.ALO");
    CHECK(snow && snow->emitters.size() == 1);
    if (snow && !snow->emitters.empty()) {
        const EmitterDef& e = snow->emitters[0];
        std::printf("snow emitter P_SNOWSLEET: blend %u, pool %u, cube %g, camera distance %g, fade %g / %g\n", e.blend_mode, e.pool,
                    e.weather_cube_size, e.weather_camera_distance, e.weather_fade_start, e.weather_fade_length);
        CHECK(e.weather && e.blend_mode == 1 && e.pool == 2000 && e.weather_cube_size == 400.0f && e.weather_camera_distance == 400.0f &&
              e.weather_fade_start == 0.0f && e.weather_fade_length == 300.0f);
        // A Hoth view: the cube centre at the ground near a base, the flakes over the whole cube.
        const assets::Float3 centre{-1200.0f, 900.0f, 40.0f};
        uint32_t lit = 0, n = 0;
        for (float x = -200.0f; x <= 200.0f; x += 50.0f)
            for (float y = -200.0f; y <= 200.0f; y += 50.0f)
                for (float z = -200.0f; z <= 200.0f; z += 50.0f, ++n)
                    lit += weather_fade(e, weather_fade_distance(centre, {x, y, z})) == 1.0f ? 1u : 0u;
        CHECK(n > 0 && lit == n);
        ParticleWorld w(1u << 20);
        w.set_throttle(false);
        const auto h = w.create(snow, {});
        const float one_i = 1.0f;
        w.set_scalar(h, SystemScalar::Detail, std::span<const float>(&one_i, 1), 0.0f);
        w.update(ParticleWorld::tick_delta(1));
        CHECK(w.valid(h) && w.system(h)->emitters[0].live == 2000);
    }
    const SystemPtr rain = lib.get("P_RAIN_MED00.ALO");
    CHECK(rain && std::any_of(rain->emitters.begin(), rain->emitters.end(), [](const EmitterDef& e) { return e.weather; }));
    if (rain) {
        ParticleWorld w(1u << 20);
        w.set_throttle(false);
        const auto h = w.create(rain, {});
        auto detail = [&](float x) { w.set_scalar(h, SystemScalar::Detail, std::span<const float>(&x, 1), 0.0f); };
        detail(0.0f);
        for (int t = 0; t < 5; ++t) w.update(ParticleWorld::tick_delta(1));
        const bool clear_ok = w.valid(h) && !ParticleWorld::camera_relative(*w.system(h));
        detail(1.0f);
        w.update(ParticleWorld::tick_delta(1));
        uint32_t n = 0;
        if (const SystemState* s = w.system(h))
            for (const EmitterState& e : s->emitters) n += e.live;
        std::printf("rain emitter P_RAIN_MED00: %zu emitters, %u particles at intensity 1\n", rain->emitters.size(), n);
        CHECK(clear_ok && n > 0 && ParticleWorld::camera_relative(*w.system(h)));
    }
}

// ------------------------------------------------------------------------------------------ blend mode 11 (#313)
static bool near3(const render::Float3& a, const render::Float3& b, float eps = 1e-4f) {
    return std::fabs(a.x - b.x) < eps && std::fabs(a.y - b.y) < eps && std::fabs(a.z - b.z) < eps;
}

static void test_bump() {
    // Draw modes (SPEC 3.1): 11 is the bump draw unless the effect runs t0 (0x182a60); heat emitters stay PrimAlpha.
    EmitterDef e = basic_emitter(10, 1.0f);
    const uint32_t want[12] = {kDrawOpaque, kDrawAdditive, kDrawAlpha, kDrawModulate, kDrawAdditive, kDrawAlpha,
                               kDrawModulate, kDrawAlpha, kDrawAlpha, kDrawAlpha, kDrawAlpha, kDrawBump};
    for (uint32_t m = 0; m < 12; ++m) {
        e.blend_mode = m;
        CHECK(particle_draw_mode(e) == want[m]);
    }
    e.blend_mode = 11;
    CHECK(particle_draw_mode(e, false) == kDrawAlpha);
    e.heat = true;
    CHECK(particle_draw_mode(e) == kDrawAlpha);

    // Scene light: DIR_LIGHT_VEC_0 normalised, DIFFUSE = colour x intensity, SPECULAR = specular x 2 x intensity, the fill SH.
    render::Lighting l;
    l.sun.direction = {0, 0, 2};
    l.sun.color = {0.5f, 1.0f, 1.0f};
    l.sun.specular = {0.25f, 0.5f, 1.0f};
    l.sun.intensity = 2.0f;
    l.fill[0].intensity = l.fill[1].intensity = 0.0f;
    l.ambient = {0.1f, 0.2f, 0.3f};
    const BumpLight bl = bump_light(l);
    CHECK(near3(bl.vector, {0, 0, 1}) && near3(bl.diffuse, {1, 2, 2}) && near3(bl.specular, {1, 2, 4}));
    const render::SceneLightConstants slc = render::scene_light_constants(l);
    for (size_t i = 0; i < bl.sph_fill.size(); ++i) CHECK(std::memcmp(&bl.sph_fill[i], &slc.sph_fill[i], sizeof bl.sph_fill[i]) == 0);
    CHECK(near3(bump_fill(bl, {0, 0, 5}), {0.1f, 0.2f, 0.3f}, 1e-3f));  // ambient only: the sun is not in the fill
    l.sun.intensity = 0.0f;
    CHECK(near3(bump_light(l).vector, {0, 0, 0}));

    // Tangent frame: T = the quad's rotated right axis, N = the view's z axis, B = cross(N, T).
    const render::Float3 right{1, 0, 0}, up{0, 1, 0}, back{0, 0, 1};
    const BumpFrame f0 = bump_frame(0.0f, right, up, back);
    CHECK(near3(f0.t, right) && near3(f0.b, up) && near3(f0.n, back));
    const BumpFrame f90 = bump_frame(1.5707963f, right, up, back);
    CHECK(near3(f90.t, up) && near3(f90.b, {-1, 0, 0}));
    CHECK(near3(bump_tangent(f0, {0, 0, 3}), {0, 0, 1}) && near3(bump_tangent(f90, {1, 0, 0}), {0, -1, 0}));
    CHECK(near3(bump_tangent(f0, {0, 0, 0}), {0, 0, 0}));

    // Pixel (bump_ps / bump_spec_ps): 2 x base x (saturate(n.L) x light diffuse + fill) [+ n.a x saturate(n.H)^5 x specular].
    BumpLight unit;
    unit.diffuse = {1, 1, 1};
    unit.specular = {2, 2, 2};
    const assets::Float4 flat{0.5f, 0.5f, 1.0f, 1.0f}, base{0.5f, 0.25f, 1.0f, 0.8f};
    const render::Float3 fill{0.1f, 0.1f, 0.1f}, z{0, 0, 1};
    auto near4 = [](const assets::Float4& a, float r, float g, float b, float al) {
        return std::fabs(a.x - r) < 1e-4f && std::fabs(a.y - g) < 1e-4f && std::fabs(a.z - b) < 1e-4f && std::fabs(a.w - al) < 1e-4f;
    };
    CHECK(near4(bump_shade(base, flat, 0.5f, z, z, fill, unit, false), 1.1f, 0.55f, 2.2f, 0.4f));
    CHECK(near4(bump_shade(base, flat, 0.5f, z, z, fill, unit, true), 3.1f, 2.55f, 4.2f, 0.4f));
    const render::Float3 h60{0.8660254f, 0.0f, 0.5f};  // n.H = 0.5: 0.5^5 x 2 = 0.0625 (the power is 5, not 8)
    CHECK(near4(bump_shade(base, flat, 0.5f, z, h60, fill, unit, true), 1.1625f, 0.6125f, 2.2625f, 0.4f));
    const assets::Float4 matte{0.5f, 0.5f, 1.0f, 0.0f};  // normal-map alpha = gloss
    CHECK(near4(bump_shade(base, matte, 0.5f, z, z, fill, unit, true), 1.1f, 0.55f, 2.2f, 0.4f));
    CHECK(near4(bump_shade(base, flat, 0.5f, {0, 0, -1}, z, fill, unit, false), 0.1f, 0.05f, 0.2f, 0.4f));  // lit from behind
    // Alpha test ALPHAREF 8, GREATER.
    CHECK(bump_shade({1, 1, 1, 8.0f / 255.0f}, flat, 1.0f, z, z, fill, unit, false).w == 0.0f);
    CHECK(bump_shade({1, 1, 1, 9.0f / 255.0f}, flat, 1.0f, z, z, fill, unit, false).w > 0.0f);
    std::printf("bump (blend mode 11): OK\n");
}

// ------------------------------------------------------------------------------------------ GPU
struct Gpu : render::test::GpuCore {
    render::Renderer renderer;
};

using Offscreen = render::test::OffscreenColorOnly;  // alamo/render/offscreen.hpp

static bool frame(Gpu& g, Offscreen& o, const render::ViewMatrices& vm, std::span<const render::Instance> inst,
                  render::RecordOptions ro, render::DrawStats* stats = nullptr) {
    rhi::Frame* f = g.ring.begin_frame();
    if (!f) return false;
    VkCommandBuffer cmd = f->cmd();
    const rhi::DeviceFns& fn = g.ctx.vkd();
    const rhi::AcquireResult acq = g.up.record_acquires(cmd);
    render::PassTarget pt;
    pt.color = o.color.handle;
    pt.color_view = o.color.view;
    pt.extent = {o.w, o.h};
    pt.clear[0] = 0.02f;
    pt.clear[1] = 0.02f;
    pt.clear[2] = 0.06f;
    pt.color_after = rhi::ImageState::TransferSrc;
    const bool drawn = g.renderer.render(*f, cmd, pt, vm, inst, render::DrawMode::Unlit, ro, stats);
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

// #1374 reactive mask: one small white additive dot (object space, so it follows its system) that jumps ~9 px every frame
// and so never builds up TAA history. Its peak brightness with AA off; with TAA and the reactive mask it keeps at least
// 80 % of that; with TAA and the mask off (taa_reactive false: the look before #1374, what erased the Hoth snow) it
// fades to a fraction. A blended non-weather particle writes no mask, and its TAA frames are byte for byte the frames
// with the mask switched off.
static void test_reactive_mask(Gpu& g, Offscreen& o, ParticleWorld& world, ParticleRenderer& pr, const render::RecordOptions& base) {
    render::OrbitCamera c;
    c.target = {0, 0, 0};
    c.yaw = 1.5707963f;
    c.pitch = 0.3f;
    c.distance = 230.0f;
    const render::ViewMatrices v = render::make_view(c, o.w, o.h, 1.0f, 5000.0f);
    auto to_px = [&](const render::Float3& p, float (&out)[2]) {
        const render::Float4 cl = v.view_proj * render::Float4{p.x, p.y, p.z, 1.0f};
        out[0] = (cl.x / cl.w * 0.5f + 0.5f) * static_cast<float>(o.w);
        out[1] = (0.5f - cl.y / cl.w * 0.5f) * static_cast<float>(o.h);
    };
    // The world axis that moves most on screen, and its pixels per world unit.
    float p0[2], px_[2], py_[2];
    to_px({0, 0, 0}, p0);
    to_px({1, 0, 0}, px_);
    to_px({0, 1, 0}, py_);
    const float sx = std::hypot(px_[0] - p0[0], px_[1] - p0[1]), sy = std::hypot(py_[0] - p0[0], py_[1] - p0[1]);
    const bool along_x = sx >= sy;
    const float ppu = along_x ? sx : sy;
    CHECK(ppu > 0.5f);
    constexpr int kFrames = 24;
    const float step = 9.0f / ppu;  // world units per frame: ~9 px
    auto place = [&](int f) {
        const float d = (static_cast<float>(f) - kFrames / 2.0f) * step;
        return along_x ? render::Float3{d, 0, 0} : render::Float3{0, d, 0};
    };
    struct Run {
        float min_peak = 1e9f, mean_peak = 0.0f;
        uint32_t reactive_draws = 0;
        bool ok = true;
        std::vector<uint8_t> last;
    };
    // `taa` / `reactive`: the options; `move`: the dot jumps every frame (else it sits at the origin); blend 1 or 2.
    auto run = [&](bool taa, bool reactive, bool move, uint32_t blend) {
        Run r;
        EmitterDef e = basic_emitter(1, 1000.0f, 2.5f / ppu);  // a ~2.5 px square
        e.color_texture = "SYN_WHITE";
        e.blend_mode = blend;
        for (float& a : e.tracks[kAlpha].v) a = 1.0f;
        e.object_space = true;
        const ParticleWorld::Handle h = world.create(one(e, "SYN_REACTIVE"), {});
        render::RecordOptions ro = base;
        ro.taa = taa;
        ro.taa_reactive = reactive;
        ro.taa_sharpen = 0.0f;
        g.renderer.reset_taa_history();
        uint32_t measured = 0;
        for (int f = 0; f < kFrames; ++f) {
            const render::Float3 at = move ? place(f) : render::Float3{0, 0, 0};
            assets::Mat3x4 t;
            t.m[0][3] = at.x;
            t.m[1][3] = at.y;
            t.m[2][3] = at.z;
            world.set_transform(h, t);
            world.update(ParticleWorld::tick_delta(1));
            r.ok = frame(g, o, v, {}, ro) && r.ok;
            r.reactive_draws = std::max(r.reactive_draws, pr.last_stats().reactive_draws);
            if (f < 8) continue;  // the dot exists and TAA has a history from here on
            float c2[2];
            to_px(at, c2);
            const auto* px = static_cast<const uint8_t*>(o.readback.mapped());
            int peak = 0;
            for (int y = static_cast<int>(c2[1]) - 6; y <= static_cast<int>(c2[1]) + 6; ++y)
                for (int x = static_cast<int>(c2[0]) - 6; x <= static_cast<int>(c2[0]) + 6; ++x) {
                    if (x < 0 || y < 0 || x >= static_cast<int>(o.w) || y >= static_cast<int>(o.h)) continue;
                    const uint8_t* q = px + (static_cast<size_t>(y) * o.w + static_cast<size_t>(x)) * 4;
                    peak = std::max(peak, static_cast<int>(std::max(q[0], std::max(q[1], q[2]))));
                }
            r.min_peak = std::min(r.min_peak, static_cast<float>(peak));
            r.mean_peak += static_cast<float>(peak);
            ++measured;
        }
        r.mean_peak /= static_cast<float>(std::max(measured, 1u));
        const auto* px = static_cast<const uint8_t*>(o.readback.mapped());
        r.last.assign(px, px + static_cast<size_t>(o.w) * o.h * 4);
        world.set_visible(h, false);
        world.release(h);
        world.update(ParticleWorld::tick_delta(1));
        return r;
    };
    const Run off = run(false, true, true, 1), on = run(true, true, true, 1), bare = run(true, false, true, 1);
    std::printf("gpu: #1374 moving additive dot - peak AA off %.0f, TAA + reactive mask min %.0f mean %.0f (%u mask draws), "
                "TAA without mask mean %.0f\n",
                off.mean_peak, on.min_peak, on.mean_peak, on.reactive_draws, bare.mean_peak);
    CHECK(off.ok && on.ok && bare.ok);
    CHECK(off.mean_peak > 150.0f);
    CHECK(on.reactive_draws >= 1 && bare.reactive_draws == 0 && off.reactive_draws == 0);
    CHECK(on.min_peak >= 0.8f * off.mean_peak);
    CHECK(bare.mean_peak < 0.5f * off.mean_peak);  // the bug the mask fixes: without it the dot fades
    // Mask 0 changes nothing: a still alpha-blended (non-weather) dot writes no mask; the TAA frames match bit for bit.
    const Run still_on = run(true, true, false, 2), still_off = run(true, false, false, 2);
    CHECK(still_on.ok && still_off.ok && still_on.reactive_draws == 0);
    CHECK(still_on.last == still_off.last);
    std::printf("gpu: #1374 reactive mask: %s\n", g_fail ? "FAILED" : "ok");
}

// Both the scene and the reactive pass must be ready before BattleView::settled can reveal a menu battle.
static void test_hook_readiness(Gpu& g, Offscreen& o, const render::ViewMatrices& vm, const render::RecordOptions& warm) {
    struct Hook final : render::SceneHook {
        bool scene_ready = false, mask_ready = false;
        bool warm_pipelines(const render::SceneHookPass&, bool reactive) override { return reactive ? mask_ready : scene_ready; }
        void prepare(rhi::Frame&, VkCommandBuffer, const render::ViewMatrices&) override {}
        bool has(render::PhaseBucket) const override { return false; }
        void draw(const render::SceneHookPass&) override {}
    } hook;
    g.renderer.set_scene_hook(&hook);
    render::DrawStats stats;
    CHECK(frame(g, o, vm, {}, warm, &stats) && stats.pending_pipeline == 2);
    hook.scene_ready = true;
    CHECK(frame(g, o, vm, {}, warm, &stats) && stats.pending_pipeline == 1);
    hook.mask_ready = true;
    CHECK(frame(g, o, vm, {}, warm, &stats) && stats.pending_pipeline == 0);
    g.renderer.set_scene_hook(nullptr);
}

// #1894 the saved pipeline cache: a renderer given a folder writes particle_pipeline_cache_path() there at shutdown (its
// compute pipelines and the draw pipelines warmed for the frame's passes); the next init in that folder loads it and builds
// the same pipelines from it.
static void test_saved_pipeline_cache(Gpu& g, Offscreen& o, const render::ViewMatrices& vm, const render::RecordOptions& warm) {
    const fs::path dir = fs::temp_directory_path() / "alamo_render_particles_tests_pso";
    std::error_code ec;
    remove_all_long(dir, ec);
    const fs::path file = particle_pipeline_cache_path(dir, g.ctx.caps());
    ParticleWorld world(1u << 12);
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    rhi::PipelineCacheStats runs[2];
    bool loaded[2] = {true, false};
    for (int run = 0; run < 2; ++run) {
        ParticleRenderer pr;
        const bool ok = pr.init(g.ctx, g.alloc, g.up, world, nullptr, dir);
        CHECK(ok);
        if (!ok) break;
        loaded[run] = pr.pipeline_cache_loaded();
        g.renderer.set_scene_hook(&pr);
        pr.set_job_system(&js);
        CHECK(frame(g, o, vm, {}, warm));
        pr.set_job_system(nullptr);  // waits for the draw pipeline jobs
        g.renderer.set_scene_hook(nullptr);
        runs[run] = pr.pipeline_stats();
        g.ring.wait_idle();
        pr.shutdown();
        std::vector<uint8_t> bytes;
        CHECK(read_host_file(file, bytes) && bytes.size() > rhi::kPipelineCacheFileHeader);
    }
    std::printf("gpu: saved pipeline cache - run 1: %llu built (%llu cache hits, %.2f ms), run 2: %llu built (%llu cache hits, %.2f ms, "
                "cache %s)\n",
                static_cast<unsigned long long>(runs[0].created), static_cast<unsigned long long>(runs[0].hits), runs[0].total_ms,
                static_cast<unsigned long long>(runs[1].created), static_cast<unsigned long long>(runs[1].hits), runs[1].total_ms,
                loaded[1] ? "loaded" : "empty");
    CHECK(!loaded[0] && loaded[1]);
    CHECK(runs[0].created > 4 && runs[1].created == runs[0].created);  // the compute pipelines and the warmed draw ones
    CHECK(runs[0].failed == 0 && runs[1].failed == 0);
    remove_all_long(dir, ec);
}

// A GPU buffer's contents (created with TRANSFER_SRC), the device idle.
template <class T>
static std::vector<T> read_back(Gpu& g, const rhi::Buffer& src) {
    rhi::Buffer host;
    if (!g.alloc.create_buffer(src.size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, rhi::MemoryUsage::Readback, host, "test.readback")) return {};
    const bool ok = g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        const rhi::DeviceFns& fn = g.ctx.vkd();
        const VkMemoryBarrier2 written = rhi::memory_barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                                             VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        rhi::cmd_barrier(fn, cmd, {}, {}, {&written, 1});
        const VkBufferCopy all{0, 0, src.size};
        fn.vkCmdCopyBuffer(cmd, src.handle, host.handle, 1, &all);
        const VkMemoryBarrier2 copied = rhi::memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                            VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        rhi::cmd_barrier(fn, cmd, {}, {}, {&copied, 1});
    });
    g.alloc.invalidate(host.alloc);
    std::vector<T> out(ok ? src.size / sizeof(T) : 0);
    if (ok) std::memcpy(out.data(), host.mapped(), out.size() * sizeof(T));
    g.alloc.destroy(host);
    return out;
}

// #1957 the indirect draws: every drawn emitter's instance count is its live particle count, its instances take exactly the
// live slots (in slot order when it is not sorted, back-to-front when it is: what the blended result depends on), and the
// frame records one sort dispatch however many emitters sort. Particles that died on the ground are live on the CPU until
// their lifetime ends but are not drawn.
static void test_live_draws(Gpu& g, Offscreen& o, const render::ViewMatrices& vm, const render::RecordOptions& ro) {
    ParticleWorld world(1u << 16);
    world.set_throttle(false);
    ParticleRenderer pr;
    const bool init = pr.init(g.ctx, g.alloc, g.up, world, nullptr);
    CHECK(init);
    if (!init) return;
    g.renderer.set_scene_hook(&pr);
    auto place = [](float x) {
        assets::Mat3x4 t;
        t.m[0][3] = x;
        return t;
    };
    std::vector<ParticleWorld::Handle> hs;
    for (const SystemPtr& s : synthetic_systems()) hs.push_back(world.create(s, place(0.0f)));  // additive, sorted, heat, linked
    // Alpha emitters with random lifetimes: free slots all over the pool, from a part of one 32-slot word to 4800 slots.
    for (const bool sorted : {false, true})
        for (const uint32_t pps : {7u, 200u, 1600u}) {
            EmitterDef e = basic_emitter(pps, 3.0f, 2.0f);
            e.blend_mode = 2;
            e.depth_sort = sorted;
            e.random_lifetime = 0.9f;
            e.position.kind = 3;
            e.position.sphere_radius = 20.0f;
            const SystemPtr s = one(e);
            for (int i = 0; i < 3; ++i) hs.push_back(world.create(s, place(20.0f * static_cast<float>(i - 1))));
        }
    // Sorted, every particle flying straight away from the camera: back-to-front is oldest first.
    EmitterDef receding = basic_emitter(200, 3.0f, 2.0f);
    receding.name = "RECEDING";
    receding.blend_mode = 2;
    receding.depth_sort = true;
    receding.random_lifetime = 0.9f;
    receding.velocity.kind = 0;
    for (int c = 0; c < 3; ++c) receding.velocity.point[c] = -30.0f * vm.view.m[2][c];
    assets::Mat3x4 centre;  // on the view axis
    centre.m[2][3] = 15.0f;
    hs.push_back(world.create(one(receding), centre));
    for (int f = 0; f < 120; ++f) {
        world.update(ParticleWorld::tick_delta(1));
        CHECK(frame(g, o, vm, {}, ro));
    }
    const ParticleFrameStats st = pr.last_stats();
    CHECK(st.systems_culled == 0);
    CHECK(st.compact_dispatches == 1);
    if (pr.sort_supported()) CHECK(st.sorted_emitters >= 10 && st.sort_dispatches == 1);
    const auto args = read_back<VkDrawIndirectCommand>(g, pr.draw_args());
    const auto order = read_back<uint32_t>(g, pr.draw_order());
    uint32_t entry = 0, instances = 0, pools = 0, holes = 0;
    world.for_each([&](uint32_t, const SystemState& s) {
        for (const EmitterState& e : s.emitters) {
            if (e.live == 0) continue;
            CHECK(entry < args.size() && e.base + e.pool <= order.size());
            if (entry >= args.size() || e.base + e.pool > order.size()) return;
            const VkDrawIndirectCommand& a = args[entry++];
            CHECK(a.vertexCount == 6 && a.instanceCount == e.live && a.firstVertex == 0 && a.firstInstance == 0);
            std::vector<uint32_t> live;
            for (uint32_t k = 0; k < e.pool; ++k)
                if (e.life[k] >= 0.0f) live.push_back(k);
            std::vector<uint32_t> drawn(order.begin() + e.base, order.begin() + e.base + std::min(a.instanceCount, e.pool));
            if (e.def->name == "RECEDING" && pr.sort_supported())
                CHECK(std::is_sorted(drawn.begin(), drawn.end(), [&](uint32_t a, uint32_t b) { return e.age[a] > e.age[b]; }));
            if (e.def->sorted()) std::sort(drawn.begin(), drawn.end());
            CHECK(drawn == live);
            instances += a.instanceCount;
            pools += e.pool;
            if (!live.empty() && live.back() + 1 != live.size()) ++holes;
        }
    });
    CHECK(entry == st.emitters_drawn && holes >= 10);
    std::printf("gpu: #1957 %u emitters drawn with %u instances (pools: %u), %u sorted in %u dispatch\n", entry, instances, pools,
                st.sorted_emitters, st.sort_dispatches);
    // Dead on the ground: 40 particles per second fall from z = 5 and are hidden from the hit on.
    const std::vector<float> flat(21u * 21u, 0.0f);
    CHECK(pr.set_terrain(flat, 21, 21, 20.0f));
    for (const bool sorted : {false, true}) {
        for (const auto h : hs) world.set_visible(h, false);
        EmitterDef e = basic_emitter(40, 3.0f, 2.0f);
        e.blend_mode = 2;
        e.depth_sort = sorted;
        e.gravity = 90.0f;
        e.ground_behavior = 1;
        assets::Mat3x4 t;
        t.m[2][3] = 5.0f;
        const ParticleWorld::Handle h = hs.emplace_back(world.create(one(e), t));
        for (int f = 0; f < 60; ++f) {
            world.update(ParticleWorld::tick_delta(1));
            CHECK(frame(g, o, vm, {}, ro));
        }
        const auto hidden = read_back<VkDrawIndirectCommand>(g, pr.draw_args());
        const uint32_t drawn = hidden.empty() ? 0 : hidden[0].instanceCount;
        std::printf("gpu: #1957 ground kill: %u of %u live particles drawn\n", drawn, live(world, h));
        CHECK(pr.last_stats().emitters_drawn == 1 && drawn > 0 && drawn < live(world, h) / 2);
    }
    g.renderer.set_scene_hook(nullptr);
    g.ring.wait_idle();
    pr.shutdown();
}

static void test_gpu(const std::string& src_dir) {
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
    cd.app_name = "alamo_render_particles_tests";
    cd.validation = strict ? rhi::Validation::Required : rhi::Validation::IfAvailable;
    if (!g.ctx.init(cd)) {
        CHECK(!strict);
        std::printf("SKIP gpu: no suitable Vulkan 1.3 device\n");
        return;
    }
    std::printf("gpu: %s, validation %s\n", g.ctx.caps().name.c_str(), g.ctx.validation_enabled() ? "on" : "off");
    rhi::FrameRingDesc fd;
    fd.frames_in_flight = 2;
    fd.uniform_bytes = 16ull << 20;
    CHECK(g.alloc.init(g.ctx) && g.up.init(g.ctx, g.alloc) && g.ring.init(g.ctx, g.alloc, fd));
    render::RendererDesc rd;
    rd.color_format = VK_FORMAT_R8G8B8A8_UNORM;
    rd.translated = false;
    const bool rinit = g.renderer.init(g.ctx, g.alloc, g.up, rd);
    CHECK(rinit);
    g.renderer.set_frame_ring(&g.ring);
    ParticleWorld world(1u << 18);
    world.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
    ParticleRenderer pr;
    // Built-in textures for the bump draw (#313); every other name is "missing" (the soft dot).
    auto textures = [](std::string_view name) -> std::shared_ptr<const assets::TextureAsset> {
        const int kind = name == "SYN_WHITE" ? 0 : name == "SYN_BUMP_FLAT" ? 1 : name == "SYN_BUMP_AWAY" ? 2 : name == "SYN_BUMP_DOME" ? 3 : -1;
        if (kind < 0) return nullptr;
        auto t = std::make_shared<assets::TextureAsset>();
        t->name = std::string(name);
        t->format = assets::TextureFormat::RGBA8;
        t->width = t->height = 32;
        t->mip_levels = 1;
        t->data.resize(32 * 32 * 4);
        for (uint32_t y = 0; y < 32; ++y)
            for (uint32_t x = 0; x < 32; ++x) {
                uint8_t* p = &t->data[(y * 32 + x) * 4];
                const float u = (static_cast<float>(x) + 0.5f) / 16.0f - 1.0f, v = 1.0f - (static_cast<float>(y) + 0.5f) / 16.0f;
                float n[3] = {0.0f, 0.0f, kind == 2 ? -1.0f : 1.0f};
                if (kind == 3) {  // a hemisphere: n = (u, v, sqrt(1 - u^2 - v^2)), the rim clamped to the unit circle
                    const float r = std::sqrt(u * u + v * v), s = r > 1.0f ? 1.0f / r : 1.0f;
                    n[0] = u * s;
                    n[1] = v * s;
                    n[2] = std::sqrt(std::max(0.0f, 1.0f - n[0] * n[0] - n[1] * n[1]));
                }
                for (int c = 0; c < 3; ++c)
                    p[c] = kind == 0 ? uint8_t{255} : static_cast<uint8_t>(std::lround(std::clamp(n[c] * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
                p[3] = kind == 0 ? uint8_t{255} : uint8_t{0};
            }
        t->levels.push_back({0, 0, 32, 32, 0, t->data.size()});
        return t;
    };
    const bool pinit = rinit && pr.init(g.ctx, g.alloc, g.up, world, textures);
    CHECK(pinit);
    Offscreen o;
    CHECK(o.create(g, 640, 360));
    if (pinit) {
        render::OrbitCamera cam;
        cam.target = {0, 0, 15};
        cam.yaw = 1.5707963f;
        cam.pitch = 0.25f;
        cam.distance = 230.0f;
        const render::ViewMatrices vm = render::make_view(cam, o.w, o.h, 1.0f, 5000.0f);
        render::RecordOptions ro;
        ro.post = false;
        ro.shadows = false;
        // A covered menu frame can have no particles. A later camera cut must not compile the first visible draws.
        render::RecordOptions warm = ro;
        warm.warm_scene_hook = true;
        warm.taa = true;
        test_hook_readiness(g, o, vm, warm);
        g.renderer.set_scene_hook(&pr);
        {
            jobs::JobSystem js(jobs::JobSystemConfig{2});
            pr.set_job_system(&js);
            CHECK(frame(g, o, vm, {}, warm));
            pr.set_job_system(nullptr);
            const auto jobs_run = js.executed_per_slot();
            CHECK(std::any_of(jobs_run.begin(), jobs_run.end(), [](uint64_t count) { return count > 0; }));
            // The demo requests warm-up on every frame, including menu re-entry without a fade.
            pr.set_job_system(&js);
            CHECK(frame(g, o, vm, {}, warm));
            pr.set_job_system(nullptr);
            CHECK(js.executed_per_slot() == jobs_run);
        }
        CHECK(pr.last_stats().draw_calls == 0);
        if (g.renderer.msaa_samples(4) == 4) {
            warm.taa = false;
            warm.msaa = 4;
            CHECK(frame(g, o, vm, {}, warm));
        }
        const auto warmed = pr.pipeline_stats();
        const std::vector<SystemPtr> syn = synthetic_systems();
        std::vector<ParticleWorld::Handle> hs;
        for (size_t i = 0; i < syn.size(); ++i) {
            assets::Mat3x4 t;
            t.m[0][3] = (static_cast<float>(i) - 2.0f) * 45.0f;
            hs.push_back(world.create(syn[i], t));
        }
        world.set_water(hs[1], true);  // smoke in bucket 7
        bool ok = true;
        uint32_t max_draws = 0, sorted = 0, water = 0;
        for (int f = 0; f < 45; ++f) {
            // Systems move: the fire orbits (interpolated spawns, inherit velocity path).
            assets::Mat3x4 t;
            t.m[0][3] = -90.0f + 10.0f * std::sin(0.2f * static_cast<float>(f));
            t.m[1][3] = 10.0f * std::cos(0.2f * static_cast<float>(f));
            world.set_transform(hs[0], t);
            world.update(ParticleWorld::tick_delta(1));
            ok = frame(g, o, vm, {}, ro) && ok;
            max_draws = std::max(max_draws, pr.last_stats().draw_calls);
            sorted = std::max(sorted, pr.last_stats().sorted_emitters);
            water = std::max(water, pr.last_stats().water_draws);
        }
        const ParticleFrameStats& ps = pr.last_stats();
        std::printf("gpu: %u systems, %u drawn, %u draw calls (%u water, %u transparent), %u sorted emitters, %u live particles\n",
                    ps.systems, ps.systems_drawn, ps.draw_calls, ps.water_draws, ps.transparent_draws, ps.sorted_emitters,
                    world.stats().live_particles);
        CHECK(ok && max_draws >= 5 && water >= 1 && (sorted >= 1 || !pr.sort_supported()));
        const auto* px = static_cast<const uint8_t*>(o.readback.mapped());
        uint32_t lit = 0;
        for (size_t i = 0; i < static_cast<size_t>(o.w) * o.h; ++i)
            if (px[i * 4] > 60 || px[i * 4 + 1] > 60) ++lit;
        std::printf("gpu: %u particle pixels\n", lit);
        CHECK(lit > 2000);
        std::vector<uint8_t> rgba(px, px + static_cast<size_t>(o.w) * o.h * 4);
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
        const std::string png = ::alamo::test::artifact_dir() + "/particles_synthetic.png";
        CHECK(render::write_png_rgba(png, o.w, o.h, rgba));
        std::printf("wrote %s\n", png.c_str());
        // [port] MSAA 4x: the hook's Water / Transparent draws go into the multisampled scene (pipelines per sample count).
        if (g.renderer.msaa_samples(4) == 4) {
            render::RecordOptions mo = ro;
            mo.msaa = 4;
            bool mok = true;
            for (int f = 0; f < 3; ++f) mok = frame(g, o, vm, {}, mo) && mok;
            uint32_t mlit = 0;
            for (size_t i = 0; i < static_cast<size_t>(o.w) * o.h; ++i)
                if (px[i * 4] > 60 || px[i * 4 + 1] > 60) ++mlit;
            std::printf("gpu: MSAA 4x: %u draw calls, %u particle pixels\n", pr.last_stats().draw_calls, mlit);
            CHECK(mok && pr.last_stats().draw_calls >= 5 && mlit > lit / 2);
            CHECK(frame(g, o, vm, {}, ro));  // back to one sample
        }
        // Hidden systems keep updating but draw nothing.
        world.for_each([&](uint32_t, const SystemState&) {});
        for (auto h : hs) world.set_visible(h, false);
        world.update(0.03f);
        CHECK(frame(g, o, vm, {}, ro) && pr.last_stats().draw_calls == 0 && pr.last_stats().systems_hidden >= 1);
        // ground behaviour over a flat terrain at z = 0 - falling particles pass below it (0x2F = 0), die on it (1)
        // or bounce off it (2). Lit pixels under each system's ground point: many for 0, (almost) none for 1 and 2.
        {
            std::vector<float> flat(21u * 21u, 0.0f);
            CHECK(pr.set_terrain(flat, 21, 21, 20.0f));
            ParticleWorld::Handle gh[3] = {};
            const float gx[3] = {100.0f, 200.0f, 300.0f};
            for (uint32_t k = 0; k < 3; ++k) {
                auto s = std::make_shared<SystemDef>();
                s->name = "SYN_GROUND";
                EmitterDef e = basic_emitter(40, 3.0f, 5.0f);
                e.gravity = 90.0f;  // falls: z' = -90
                e.ground_behavior = k;
                e.bounciness = 0.5f;
                s->emitters.push_back(e);
                finalize_system(*s);
                assets::Mat3x4 t;
                t.m[0][3] = gx[k];
                t.m[1][3] = 200.0f;
                t.m[2][3] = 40.0f;
                gh[k] = world.create(s, t);
            }
            // A view along the row of systems' normal: pick the orbit yaw that spreads them most on screen.
            render::ViewMatrices gv{};
            float spread = -1.0f;
            float sx[3] = {}, sy = 0.0f;
            for (const float yaw : {0.0f, 1.5707963f}) {
                render::OrbitCamera c;
                c.target = {200, 200, 0};
                c.yaw = yaw;
                c.pitch = 0.05f;
                c.distance = 420.0f;
                const render::ViewMatrices v = render::make_view(c, o.w, o.h, 1.0f, 5000.0f);
                float px3[3];
                float py = 0.0f;
                for (int k = 0; k < 3; ++k) {
                    const render::Float4 cl = v.view_proj * render::Float4{gx[k], 200.0f, 0.0f, 1.0f};
                    px3[k] = (cl.x / cl.w * 0.5f + 0.5f) * static_cast<float>(o.w);
                    py = (0.5f - cl.y / cl.w * 0.5f) * static_cast<float>(o.h);
                }
                const float sp = std::min(std::fabs(px3[1] - px3[0]), std::fabs(px3[2] - px3[1]));
                if (sp > spread) {
                    spread = sp;
                    gv = v;
                    for (int k = 0; k < 3; ++k) sx[k] = px3[k];
                    sy = py;
                }
            }
            CHECK(spread > 60.0f);
            bool gok = true;
            for (int f = 0; f < 90; ++f) {
                world.update(ParticleWorld::tick_delta(1));
                gok = frame(g, o, gv, {}, ro) && gok;
            }
            CHECK(gok);
            const auto* gp = static_cast<const uint8_t*>(o.readback.mapped());
            uint32_t below[3] = {};
            for (int k = 0; k < 3; ++k) {
                const int x0 = std::max(0, static_cast<int>(sx[k]) - 20), x1 = std::min(static_cast<int>(o.w), static_cast<int>(sx[k]) + 20);
                const int y0 = std::max(0, static_cast<int>(sy) + 6), y1 = static_cast<int>(o.h);
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x) {
                        const uint8_t* q = gp + (static_cast<size_t>(y) * o.w + static_cast<size_t>(x)) * 4;
                        if (q[0] > 60 || q[1] > 60) ++below[k];
                    }
            }
            std::printf("gpu: ground behaviour - lit pixels below the ground: none %u, die %u, bounce %u\n", below[0], below[1], below[2]);
            CHECK(below[0] > 100 && below[1] < below[0] / 20 && below[2] < below[0] / 20);
            for (ParticleWorld::Handle h : gh) {
                world.set_visible(h, false);
                world.release(h);
            }
        }
        // #313 blend mode 11 (PrimParticleBumpAlpha): three opaque white particles with a flat normal map, one facing away
        // and a dome, lit by a sun near the view axis and an ambient fill. The flat and away pixels match the CPU
        // reference (particle_bump.hpp); the dome is brighter on the light's side. PNG logs/particles_bump.png.
        {
            const render::Float3 right{vm.view.m[0][0], vm.view.m[0][1], vm.view.m[0][2]};
            const render::Float3 up{vm.view.m[1][0], vm.view.m[1][1], vm.view.m[1][2]};
            const render::Float3 back{vm.view.m[2][0], vm.view.m[2][1], vm.view.m[2][2]};
            render::Lighting l;
            l.sun.direction = {back.x + 0.6f * right.x + 0.3f * up.x, back.y + 0.6f * right.y + 0.3f * up.y,
                               back.z + 0.6f * right.z + 0.3f * up.z};
            l.sun.color = {0.25f, 0.25f, 0.25f};
            l.sun.specular = {0, 0, 0};  // no highlight: the pixels are the diffuse + fill terms only
            l.sun.intensity = 1.0f;
            l.fill[0].intensity = l.fill[1].intensity = 0.0f;
            l.ambient = {0.1f, 0.1f, 0.1f};
            g.renderer.set_lighting(l);
            const char* bumps[3] = {"SYN_BUMP_FLAT", "SYN_BUMP_AWAY", "SYN_BUMP_DOME"};
            const float bx[3] = {-60.0f, 0.0f, 60.0f};
            ParticleWorld::Handle bh[3] = {};
            for (uint32_t k = 0; k < 3; ++k) {
                auto s = std::make_shared<SystemDef>();
                s->name = "SYN_BUMP";
                EmitterDef e = basic_emitter(4, 30.0f, 44.0f);
                e.blend_mode = 11;
                e.color_texture = "SYN_WHITE";
                e.bump_texture = bumps[k];
                for (float& a : e.tracks[kAlpha].v) a = 1.0f;
                s->emitters.push_back(e);
                finalize_system(*s);
                assets::Mat3x4 t;
                t.m[0][3] = bx[k];
                t.m[2][3] = 15.0f;
                bh[k] = world.create(s, t);
            }
            // The texture jobs must submit all four new images before another prepare() can drain them.
            auto uploads = [&] {
                g.ctx.wait_idle();
                uint64_t value = 0;
                CHECK(g.ctx.vkd().vkGetSemaphoreCounterValue(g.ctx.device(), g.up.timeline(), &value) == VK_SUCCESS);
                return value;
            };
            const uint64_t before = uploads();
            jobs::JobSystem js(jobs::JobSystemConfig{2});
            pr.set_job_system(&js);
            world.update(ParticleWorld::tick_delta(1));
            bool bok = frame(g, o, vm, {}, ro);
            pr.set_job_system(nullptr);
            CHECK(uploads() >= before + 4);
            for (int f = 1; f < 20; ++f) {
                world.update(ParticleWorld::tick_delta(1));
                bok = frame(g, o, vm, {}, ro) && bok;
            }
            CHECK(bok && pr.last_stats().bump_emitters == 3);
            const auto* bp = static_cast<const uint8_t*>(o.readback.mapped());
            auto pixel = [&](float wx, float dx_px) {
                const render::Float4 cl = vm.view_proj * render::Float4{wx, 0.0f, 15.0f, 1.0f};
                const int x = static_cast<int>((cl.x / cl.w * 0.5f + 0.5f) * static_cast<float>(o.w) + dx_px);
                const int y = static_cast<int>((0.5f - cl.y / cl.w * 0.5f) * static_cast<float>(o.h));
                const uint8_t* q = bp + (static_cast<size_t>(std::clamp(y, 0, static_cast<int>(o.h) - 1)) * o.w +
                                         static_cast<size_t>(std::clamp(x, 0, static_cast<int>(o.w) - 1))) * 4;
                return static_cast<int>(q[0]);
            };
            const BumpLight bl = bump_light(l);
            const BumpFrame bf = bump_frame(0.0f, right, up, back);
            const render::Float3 lt = bump_tangent(bf, bl.vector), fill = bump_fill(bl, back);
            auto want = [&](const assets::Float4& nm) {
                const assets::Float4 c = bump_shade({1, 1, 1, 1}, nm, 1.0f, lt, lt, fill, bl, false);
                return static_cast<int>(std::lround(std::clamp(c.x, 0.0f, 1.0f) * 255.0f));
            };
            const int flat = pixel(bx[0], 0), away = pixel(bx[1], 0), want_flat = want({0.5f, 0.5f, 1.0f, 0}),
                      want_away = want({0.5f, 0.5f, 0.0f, 0});
            const int dome_l = pixel(bx[2], -35), dome_r = pixel(bx[2], 35);
            std::printf("gpu: bump - flat %d (want %d), away %d (want %d), dome left %d right %d\n", flat, want_flat, away, want_away,
                        dome_l, dome_r);
            CHECK(std::abs(flat - want_flat) <= 8 && std::abs(away - want_away) <= 8 && flat > away + 40);
            CHECK(dome_r > dome_l + 20);
            std::vector<uint8_t> bump_rgba(bp, bp + static_cast<size_t>(o.w) * o.h * 4);
            for (size_t i = 3; i < bump_rgba.size(); i += 4) bump_rgba[i] = 255;
            const std::string bump_png = ::alamo::test::artifact_dir() + "/particles_bump.png";
            CHECK(render::write_png_rgba(bump_png, o.w, o.h, bump_rgba));
            std::printf("wrote %s\n", bump_png.c_str());
            for (ParticleWorld::Handle h : bh) {
                world.set_visible(h, false);
                world.release(h);
            }
        }
        // #1098 weather fade: P_SnowSleet's cube (400, 400 ahead of the eye, fade 0 / 300) over a view far from the world
        // origin. Retail's distance |2c - w| is far past the ramp there, so every flake draws unfaded; the old port rule
        // (1 - distance from the eye / 300) kept only a faint sliver of the cube's near face. PNG logs/particles_weather.png.
        {
            EmitterDef e = basic_emitter(1500, 1.0f, 6.0f);
            e.color_texture = "SYN_WHITE";
            for (float& a : e.tracks[kAlpha].v) a = 1.0f;
            e.weather = true;
            e.weather_cube_size = 400.0f;
            e.weather_camera_distance = 400.0f;
            e.weather_fade_start = 0.0f;
            e.weather_fade_length = 300.0f;
            e.position.kind = 2;
            e.position.cube_half = 200.0f;
            const ParticleWorld::Handle wh = world.create(one(e, "SYN_SNOW"), {});
            const float full = 1.0f;
            world.set_scalar(wh, SystemScalar::Detail, std::span<const float>(&full, 1), 0.0f);
            render::OrbitCamera c;
            c.target = {1500, 1500, 0};
            c.yaw = 0.4f;
            c.pitch = 0.9f;
            c.distance = 600.0f;
            const render::ViewMatrices wv = render::make_view(c, o.w, o.h, 1.0f, 5000.0f);
            bool wok = true;
            for (int f = 0; f < 4; ++f) {
                world.update(ParticleWorld::tick_delta(1));
                wok = frame(g, o, wv, {}, ro) && wok;
            }
            const auto* wp = static_cast<const uint8_t*>(o.readback.mapped());
            uint32_t bright = 0;
            for (size_t i = 0; i < static_cast<size_t>(o.w) * o.h; ++i)
                if (wp[i * 4] > 200 && wp[i * 4 + 1] > 200 && wp[i * 4 + 2] > 200) ++bright;
            std::printf("gpu: weather fade - %u live flakes, %u bright pixels\n", world.system(wh)->emitters[0].live, bright);
            CHECK(wok && world.system(wh)->emitters[0].live == 1500 && bright > 3000);
            std::vector<uint8_t> weather_rgba(wp, wp + static_cast<size_t>(o.w) * o.h * 4);
            for (size_t i = 3; i < weather_rgba.size(); i += 4) weather_rgba[i] = 255;
            const std::string weather_png = ::alamo::test::artifact_dir() + "/particles_weather.png";
            CHECK(render::write_png_rgba(weather_png, o.w, o.h, weather_rgba));
            std::printf("wrote %s\n", weather_png.c_str());
            world.set_visible(wh, false);
            world.release(wh);
        }
        // #733 the galactic midground / midforeground scenes (0x1402b6aa0 [H]: background, midground, midforeground,
        // main; each scene clears depth first). Opaque (blend 0, z-write) blobs on the view axis: a near green one and a
        // far red / blue one. Both in the main scene: the near one covers the far one. Near in the midground, far in the
        // main scene: the far one is drawn over it (the main scene comes later with depth cleared); near in the
        // midground, far in the midforeground: the same (midforeground after midground, depth cleared). The types' tags
        // pick the layer in test_render_galactic (test_effect_layers).
        {
            auto blob = [&](float r, float gch, float b, float along) {
                EmitterDef e = basic_emitter(4, 30.0f, 40.0f);
                e.blend_mode = 0;
                e.color_texture = "SYN_WHITE";
                for (float& a : e.tracks[kAlpha].v) a = 1.0f;
                for (float& c : e.tracks[kRed].v) c = r;
                for (float& c : e.tracks[kGreen].v) c = gch;
                for (float& c : e.tracks[kBlue].v) c = b;
                assets::Mat3x4 t;  // along the view axis from the target (15 up) towards the eye
                t.m[0][3] = cam.target.x + along * (vm.eye.x - cam.target.x);
                t.m[1][3] = cam.target.y + along * (vm.eye.y - cam.target.y);
                t.m[2][3] = cam.target.z + along * (vm.eye.z - cam.target.z);
                return world.create(one(e, "SYN_LAYER"), t);
            };
            const ParticleWorld::Handle nearh = blob(0.0f, 1.0f, 0.0f, 0.5f), redh = blob(1.0f, 0.0f, 0.0f, 0.0f),
                                        blueh = blob(0.0f, 0.0f, 1.0f, 0.0f);
            auto centre = [&](uint32_t layer_near, ParticleWorld::Handle farh, uint32_t layer_far, ParticleFrameStats* stats) {
                world.set_layer(nearh, static_cast<uint8_t>(layer_near));
                world.set_layer(farh, static_cast<uint8_t>(layer_far));
                world.set_visible(redh, farh == redh);
                world.set_visible(blueh, farh == blueh);
                bool lok = true;
                for (int f = 0; f < 20; ++f) {
                    world.update(ParticleWorld::tick_delta(1));
                    lok = frame(g, o, vm, {}, ro) && lok;
                }
                CHECK(lok);
                if (stats) *stats = pr.last_stats();
                const render::Float4 cl = vm.view_proj * render::Float4{cam.target.x, cam.target.y, cam.target.z, 1.0f};
                const int x = std::clamp(static_cast<int>((cl.x / cl.w * 0.5f + 0.5f) * static_cast<float>(o.w)), 0, static_cast<int>(o.w) - 1);
                const int y = std::clamp(static_cast<int>((0.5f - cl.y / cl.w * 0.5f) * static_cast<float>(o.h)), 0, static_cast<int>(o.h) - 1);
                const uint8_t* q = static_cast<const uint8_t*>(o.readback.mapped()) + (static_cast<size_t>(y) * o.w + static_cast<size_t>(x)) * 4;
                return std::array<int, 3>{q[0], q[1], q[2]};
            };
            ParticleFrameStats main_st, mid_st, fore_st;
            const std::array<int, 3> both_main = centre(0, redh, 0, &main_st);
            const std::array<int, 3> mid_main = centre(1, redh, 0, &mid_st);
            const std::array<int, 3> mid_fore = centre(1, blueh, 2, &fore_st);
            std::printf("gpu: layers - main/main (%d %d %d), midground/main (%d %d %d) %u mid draws, midground/midforeground (%d %d %d) "
                        "%u mid %u fore draws\n",
                        both_main[0], both_main[1], both_main[2], mid_main[0], mid_main[1], mid_main[2], mid_st.midground_draws, mid_fore[0],
                        mid_fore[1], mid_fore[2], fore_st.midground_draws, fore_st.midforeground_draws);
            CHECK(both_main[1] > 200 && both_main[0] < 60 && main_st.midground_draws == 0 && main_st.midforeground_draws == 0);
            CHECK(mid_main[0] > 200 && mid_main[1] < 60 && mid_st.midground_draws >= 1 && mid_st.midforeground_draws == 0);
            CHECK(mid_fore[2] > 200 && mid_fore[1] < 60 && fore_st.midground_draws >= 1 && fore_st.midforeground_draws >= 1);
            for (ParticleWorld::Handle h : {nearh, redh, blueh}) {
                world.set_visible(h, false);
                world.release(h);
            }
        }
        // #1328 corner shapes: one big white particle at the origin. Quad vs triangle geometry (0x05 = 0: half the area);
        // 0x2E ground-aligned seen edge-on (eye level) vs from above; a tail kite that trails behind the motion.
        {
            struct Shot {
                uint32_t lit = 0, left = 0, right = 0, above = 0, below = 0;
                int cx = 0, cy = 0;
                uint32_t live = 0;
                bool ok = false;
            };
            auto shoot = [&](EmitterDef e, const render::ViewMatrices& v) {
                Shot r;
                e.color_texture = "SYN_WHITE";
                for (float& a : e.tracks[kAlpha].v) a = 1.0f;
                const ParticleWorld::Handle h = world.create(one(e, "SYN_SHAPE"), {});
                r.ok = true;
                for (int f = 0; f < 4; ++f) {
                    world.update(ParticleWorld::tick_delta(1));
                    r.ok = frame(g, o, v, {}, ro) && r.ok;
                }
                r.live = world.system(h)->emitters[0].live;
                const render::Float4 cl = v.view_proj * render::Float4{0.0f, 0.0f, 0.0f, 1.0f};
                r.cx = static_cast<int>((cl.x / cl.w * 0.5f + 0.5f) * static_cast<float>(o.w));
                r.cy = static_cast<int>((cl.y / cl.w * 0.5f + 0.5f) * static_cast<float>(o.h));
                const auto* px = static_cast<const uint8_t*>(o.readback.mapped());
                for (size_t i = 0; i < static_cast<size_t>(o.w) * o.h; ++i) {
                    if (px[i * 4] <= 60) continue;
                    ++r.lit;
                    const int x = static_cast<int>(i % o.w);
                    const int y = static_cast<int>(i / o.w);
                    if (x < r.cx - 2) ++r.left;
                    else if (x > r.cx + 2) ++r.right;
                    if (y < r.cy - 2) ++r.above;
                    else if (y > r.cy + 2) ++r.below;
                }
                world.set_visible(h, false);
                world.release(h);
                return r;
            };
            render::OrbitCamera c;
            c.target = {0, 0, 0};
            c.yaw = 1.5707963f;
            c.pitch = 0.0f;
            c.distance = 230.0f;
            const render::ViewMatrices eye_level = render::make_view(c, o.w, o.h, 1.0f, 5000.0f);
            c.pitch = 1.5f;
            const render::ViewMatrices above = render::make_view(c, o.w, o.h, 1.0f, 5000.0f);
            const EmitterDef base = basic_emitter(1, 100.0f, 60.0f);
            const Shot quad = shoot(base, eye_level);
            EmitterDef te = base;
            te.geometry = 0;
            const Shot tri = shoot(te, eye_level);
            EmitterDef ge = base;
            ge.ground_aligned = true;
            const Shot g_edge = shoot(ge, eye_level), g_top = shoot(ge, above);
            const Shot quad_top = shoot(base, above);
            EmitterDef ke = base;
            ke.has_tail = true;
            ke.tail_size = 5.0f;
            ke.velocity.kind = 0;
            ke.velocity.point[0] = 1.0f;  // +x: |v_view| = 1, stretch 1 + 5 = 6
            const Shot kite = shoot(ke, eye_level);
            EmitterDef tk = ke;  // #1375: the triangle kite's base is 2s wide, centred on the particle (both sides of its axis)
            tk.geometry = 0;
            const Shot tri_kite = shoot(tk, eye_level);
            const render::Float4 ahead = eye_level.view_proj * render::Float4{1.0f, 0.0f, 0.0f, 1.0f};
            const bool moves_right = (ahead.x / ahead.w * 0.5f + 0.5f) * static_cast<float>(o.w) > static_cast<float>(kite.cx);
            const uint32_t behind = moves_right ? kite.left : kite.right, front = moves_right ? kite.right : kite.left;
            std::printf("gpu: #1328 shapes - quad %u, triangle %u, ground edge-on %u / above %u (quad above %u), kite behind %u front %u\n",
                        quad.lit, tri.lit, g_edge.lit, g_top.lit, quad_top.lit, behind, front);
            CHECK(quad.ok && tri.ok && g_edge.ok && g_top.ok && quad_top.ok && kite.ok);
            CHECK(quad.live == 1 && tri.live == 1 && kite.live == 1);
            CHECK(quad.lit > 1000 && tri.lit > quad.lit * 4 / 10 && tri.lit < quad.lit * 6 / 10);
            CHECK(g_edge.lit < quad.lit / 20 && g_top.lit > quad_top.lit * 8 / 10);
            CHECK(behind > front * 3);
            std::printf("gpu: #1375 triangle kite - lit %u, above the axis %u, below %u\n", tri_kite.lit, tri_kite.above, tri_kite.below);
            CHECK(tri_kite.ok && tri_kite.live == 1 && tri_kite.above > 200 && tri_kite.below > 200);
            CHECK(tri_kite.above * 10 > tri_kite.below * 8 && tri_kite.below * 10 > tri_kite.above * 8);
        }
        // #733 wind disturbance (particles.hlsl wind_disturbance, CPU reference render::wind_disturbance_velocity): a record
        // 50 units behind the system moving +X (R 100, v (60, 0, 0), Strength 1) pushes the particles of a 0x31 + 0x44
        // emitter towards +X until the sphere's edge (x -> 50); the same emitter without 0x44 stays at the system. The lit
        // pixels' centroid moves towards the projection of +X.
        {
            render::ViewMatrices dv{};
            float best = -1.0f, sdir[2] = {0, 0};
            for (const float yaw : {0.0f, 1.5707963f}) {
                render::OrbitCamera c;
                c.target = {0, 0, 15};
                c.yaw = yaw;
                c.pitch = 0.6f;
                c.distance = 260.0f;
                const render::ViewMatrices v = render::make_view(c, o.w, o.h, 1.0f, 5000.0f);
                auto to_px = [&](float x, float (&out)[2]) {
                    const render::Float4 cl = v.view_proj * render::Float4{x, 0.0f, 15.0f, 1.0f};
                    out[0] = (cl.x / cl.w * 0.5f + 0.5f) * static_cast<float>(o.w);
                    out[1] = (0.5f - cl.y / cl.w * 0.5f) * static_cast<float>(o.h);
                };
                float p0[2], p1[2];
                to_px(0.0f, p0);
                to_px(40.0f, p1);
                const float dx = p1[0] - p0[0], dy = p1[1] - p0[1], len = std::sqrt(dx * dx + dy * dy);
                if (len > best) {
                    best = len;
                    dv = v;
                    sdir[0] = dx / len;
                    sdir[1] = dy / len;
                }
            }
            CHECK(best > 40.0f);
            render::WindDisturbance rec;
            rec.position = {-50.0f, 0.0f, 15.0f};
            rec.velocity = {60.0f, 0.0f, 0.0f};
            rec.radius = 100.0f;
            rec.strength = 1.0f;
            rec.alpha = 1.0f;
            pr.set_wind_disturbances(std::span<const render::WindDisturbance>(&rec, 1));
            float shift[2] = {};
            for (int k = 0; k < 2; ++k) {
                EmitterDef e = basic_emitter(60, 3.0f, 4.0f);
                e.color_texture = "SYN_WHITE";
                for (float& a : e.tracks[kAlpha].v) a = 1.0f;
                e.affected_by_wind = true;  // the scene wind is zero here
                e.affected_by_wind_disturbance = k == 1;
                assets::Mat3x4 t;
                t.m[2][3] = 15.0f;
                const ParticleWorld::Handle dh = world.create(one(e, "SYN_WIND_DISTURBANCE"), t);
                bool dok = true;
                for (int f = 0; f < 60; ++f) {
                    world.update(ParticleWorld::tick_delta(1));
                    dok = frame(g, o, dv, {}, ro) && dok;
                }
                CHECK(dok);
                const auto* dp = static_cast<const uint8_t*>(o.readback.mapped());
                double sx = 0, sy = 0, n = 0;
                for (uint32_t y = 0; y < o.h; ++y)
                    for (uint32_t x = 0; x < o.w; ++x) {
                        const uint8_t* q = dp + (static_cast<size_t>(y) * o.w + x) * 4;
                        if (q[0] > 60 || q[1] > 60) {
                            sx += x;
                            sy += y;
                            n += 1;
                        }
                    }
                float p0[2];
                const render::Float4 cl = dv.view_proj * render::Float4{0.0f, 0.0f, 15.0f, 1.0f};
                p0[0] = (cl.x / cl.w * 0.5f + 0.5f) * static_cast<float>(o.w);
                p0[1] = (0.5f - cl.y / cl.w * 0.5f) * static_cast<float>(o.h);
                CHECK(n > 50);
                if (n > 0) shift[k] = static_cast<float>((sx / n - p0[0]) * sdir[0] + (sy / n - p0[1]) * sdir[1]);
                world.set_visible(dh, false);
                world.release(dh);
                world.update(ParticleWorld::tick_delta(1));
            }
            pr.set_wind_disturbances({});
            // pixels per world unit along +X at the system: best / 40
            std::printf("gpu: wind disturbance - centroid shift along +X: off %.1f px, on %.1f px (%.2f px per unit)\n", shift[0],
                        shift[1], best / 40.0f);
            CHECK(std::fabs(shift[0]) < 0.1f * best && shift[1] > 0.3f * best);
        }
        test_reactive_mask(g, o, world, pr, ro);
        CHECK(pr.pipeline_stats().failed == 0);
        CHECK(pr.pipeline_stats().created == warmed.created);
        g.renderer.set_scene_hook(nullptr);
        test_live_draws(g, o, vm, ro);
        test_saved_pipeline_cache(g, o, vm, warm);
    }
    g.ring.wait_idle();
    pr.shutdown();
    o.destroy(g);
    g.renderer.shutdown();
    g.ring.shutdown();
    g.up.shutdown();
    g.alloc.shutdown();
    CHECK(rhi::report_shutdown(g.ctx).clean());
}

// ------------------------------------------------------------------------------------------ sim CRC
#if defined(ALAMO_PARTICLES_HAVE_SIM)
struct ProxyBoxModels final : render::SimModelSource {
    const render::GpuModel* model = nullptr;
    const render::SnapshotTypeTable* table = nullptr;
    const render::GpuModel* type_model(objects::TypeIndex t) override {
        return table && table->valid(t) && !(*table)[t].model.empty() ? model : nullptr;
    }
    const render::GpuModel* named_model(const std::string&) override { return nullptr; }
};

static void test_sim() {
    std::string err;
    const fs::path dir = fs::temp_directory_path() / "alamo_render_particles_tests";
    std::error_code ec;
    remove_all_long(dir, ec);
    const auto w = render::make_synthetic_sim_world(path_to_utf8(dir), &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Space);
    // The debug box with particle proxies (engine, damage smoke with an alt index, an unresolved name).
    auto box = render::debug_box_model(render::kSyntheticModel);
    box->proxies = {{"SYN_FIRE", 0, false}, {"SYN_SMOKE_ALT0", 0, false}, {"P_MISSING_EFFECT", 0, false}};
    render::GpuModel model;
    model.uid = 4242;
    model.asset = box;
    ProxyBoxModels models;
    models.model = &model;
    models.table = &table;
    auto run = [&](bool particles, uint64_t ticks, WorldStats* out) {
        jobs::JobSystem js(jobs::JobSystemConfig{-1});
        render::SimSessionSpec ss;
        ss.seed = 11;
        render::SimSession s(w->types, js, w->map, *w->index, ss);
        render::SnapshotBuffer buf;
        render::InterpolatedFrame frame;
        render::SimInstanceBuilder builder(table);
        std::vector<render::Instance> fg, bg;
        ParticleLibrary lib;
        for (const SystemPtr& p : synthetic_systems()) lib.add(p);
        ParticleWorld pw(1u << 20);
        pw.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
        pw.set_record_packets(true);
        ProxyAttachments at(pw, lib);
        for (uint64_t t = 0; t < ticks && s.tick(); ++t) {
            if (!particles) continue;
            auto snap = std::make_shared<render::SimSnapshot>();
            render::capture_snapshot(s.host(), table, *snap, jobs::make_parallel_for(js));
            buf.publish(std::move(snap));
            const render::SnapshotBuffer::Pair p = buf.latest();
            render::interpolate(p.prev.get(), p.curr, 1.0f, render::InterpMode::Smooth, frame);
            builder.build(frame, models, fg, bg);
            sync_sim_frame(at, frame, table, models, builder);
            pw.update(ParticleWorld::tick_delta(1));
            (void)pw.take_packets();
        }
        if (out) *out = pw.stats();
        return s.host().crc_log();
    };
    const CrcLog off = run(false, 300, nullptr);
    WorldStats ps;
    const CrcLog on = run(true, 300, &ps);
    const CrcDivergence dv = first_divergence(off, on);
    std::printf("sim: particles off vs on (300 ticks): %zu vs %zu records: %s; %u systems, %u live particles, %llu spawned\n",
                off.records.size(), on.records.size(), dv.message.c_str(), ps.systems, ps.live_particles,
                static_cast<unsigned long long>(ps.spawned));
    CHECK(!dv.diverged && off.records.size() == on.records.size() && !off.records.empty());
    CHECK(ps.systems > 10 && ps.spawned > 1000);
}

// #76 t01: through the game's path (SimInstanceBuilder::build then sync_sim_frame), a SimpleSpace engine-glow unit's
// pe proxy system takes the glow tint clamp(0.8 v / V + 0.2, 0, 1) as its RGBA; its other proxy keeps 1.
static void test_sim_engine_glow() {
    std::string err;
    const fs::path dir = fs::temp_directory_path() / "alamo_render_particles_tests_glow";
    std::error_code ec;
    remove_all_long(dir, ec);
    const auto w = render::make_synthetic_sim_world(path_to_utf8(dir), &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Space);
    const objects::TypeIndex frig = w->types.resolve_name("Sim_Frigate");
    ParticleLibrary lib;
    for (const SystemPtr& p : synthetic_systems()) lib.add(p);
    auto glow_sys = std::make_shared<SystemDef>(*lib.get("SYN_FIRE"));  // an engine system named like a pe proxy
    glow_sys->name = "PE_SYN_ENGINE";
    lib.add(glow_sys);
    auto box = render::debug_box_model(render::kSyntheticModel);
    box->proxies = {{"PE_SYN_ENGINE", 0, false}, {"SYN_SMOKE", 0, false}};
    render::GpuModel model;
    model.uid = 4444;
    model.asset = box;
    ProxyBoxModels models;
    models.model = &model;
    models.table = &table;
    render::SimInstanceBuilder builder(table);
    ParticleWorld pw(1u << 18);
    pw.set_throttle(false);
    ProxyAttachments at(pw, lib);
    render::InterpolatedFrame f;
    render::SnapshotObject o;
    o.id = 20;
    o.type = frig;
    o.engine_flags = render::kEngineGlowUnit;
    o.engine_speed_ratio = 0.5f;  // 0.8 x 0.5 + 0.2 = 0.6
    f.objects.push_back(o);
    std::vector<render::Instance> fg, bg;
    builder.build(f, models, fg, bg);
    (void)sync_sim_frame(at, f, table, models, builder);
    std::vector<float> targets;
    pw.for_each([&](uint32_t, const SystemState& s) { targets.push_back(s.color_spring[0].target); });
    CHECK(targets.size() == 2 && std::fabs(targets[0] - 0.6f) < 1e-6f && targets[1] == 1.0f);
    f.objects[0].engine_speed_ratio = 1.0f;  // full speed: 1.0
    builder.build(f, models, fg, bg);
    (void)sync_sim_frame(at, f, table, models, builder);
    targets.clear();
    pw.for_each([&](uint32_t, const SystemState& s) { targets.push_back(s.color_spring[0].target); });
    CHECK(targets.size() == 2 && targets[0] == 1.0f && targets[1] == 1.0f);
}

// Int-B: sim-attached effects (SimSnapshot::effects, damaged smoke) become systems per (object, percent) and are
// released with their object.
static void test_sim_effects() {
    std::string err;
    const fs::path dir = fs::temp_directory_path() / "alamo_render_particles_tests_fx";
    std::error_code ec;
    remove_all_long(dir, ec);
    const auto w = render::make_synthetic_sim_world(path_to_utf8(dir), &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Space);
    const objects::TypeIndex frig = w->types.resolve_name("Sim_Frigate");
    auto box = render::debug_box_model(render::kSyntheticModel);  // no proxies: only the attached effects make systems
    render::GpuModel model;
    model.uid = 4343;
    model.asset = box;
    ProxyBoxModels models;
    models.model = &model;
    models.table = &table;
    render::SimInstanceBuilder builder(table);
    ParticleLibrary lib;
    for (const SystemPtr& p : synthetic_systems()) lib.add(p);
    ParticleWorld pw(1u << 18);
    pw.set_throttle(false);  // per-update stepping (the throttle: test_throttle)
    ProxyAttachments at(pw, lib);
    render::InterpolatedFrame f;
    for (objects::ObjectId id : {10, 11}) {
        render::SnapshotObject o;
        o.id = id;
        o.type = frig;
        o.position = {static_cast<float>(id) * 100.0f, 0, 0};
        f.objects.push_back(o);
    }
    auto captured = std::make_shared<render::SimSnapshot>();
    f.held = captured;
    captured->effects = {{10, "SYN_SMOKE", 75, 1}, {10, "SYN_SMOKE", 50, 2}, {11, "P_NOT_A_SYSTEM", 75, 3}, {12, "SYN_FIRE", 75, 4}};
    std::vector<render::Instance> fg, bg;
    builder.build(f, models, fg, bg);
    SimAttachStats st = sync_sim_frame(at, f, table, models, builder);
    pw.update(ParticleWorld::tick_delta(1));
    std::printf("sim effects: %u attached, %u missing, %u systems\n", st.attached, st.attached_missing, pw.stats().systems);
    CHECK(st.attached == 2 && st.attached_missing == 1 && st.synced == 2 && pw.stats().systems == 2);
    // Object 10 leaves: its two effect systems are released.
    f.objects.erase(f.objects.begin());
    builder.build(f, models, fg, bg);
    st = sync_sim_frame(at, f, table, models, builder);
    CHECK(st.attached == 0 && at.stats().released == 2);
    // R5 world effects: one at a world point, one following object 11, one whose owner is gone, one unknown asset.
    std::vector<render::SimWorldEffect> wfx(4);
    wfx[0].key = 1;
    wfx[0].asset = "SYN_SPARKS";
    wfx[0].position = {5, 6, 7};
    wfx[1].key = 2;
    wfx[1].asset = "SYN_FIRE";
    wfx[1].owner = 11;
    wfx[2].key = 3;
    wfx[2].asset = "SYN_FIRE";
    wfx[2].owner = 99;
    wfx[3].key = 4;
    wfx[3].asset = "P_NOT_A_SYSTEM";
    builder.build(f, models, fg, bg);
    st = sync_sim_frame(at, f, table, models, builder, nullptr, nullptr, wfx);
    CHECK(st.world == 2 && st.world_missing == 1);
    // R3: a contained object (garrison) gets no systems; its world effect is skipped too.
    f.objects[0].flags = static_cast<uint8_t>(f.objects[0].flags | render::kSnapContained);
    builder.build(f, models, fg, bg);
    st = sync_sim_frame(at, f, table, models, builder, nullptr, nullptr, wfx);
    CHECK(st.contained == 1 && st.world == 1 && st.synced == 0 && fg.empty());
    // Listed no more: released.
    st = sync_sim_frame(at, f, table, models, builder);
    CHECK(st.world == 0 && at.stats().released >= 1);
    // #76 t08: an anchored world effect sits at its offset from the anchor's drawn position (object 11 at x 1100),
    // pitched as given; a missing anchor skips it.
    {
        std::vector<render::SimWorldEffect> anc(2);
        anc[0].key = 7;
        anc[0].asset = "SYN_SPARKS";
        anc[0].anchor = 11;
        anc[0].position = {5, -3, 2};
        anc[1].key = 8;
        anc[1].asset = "SYN_SPARKS";
        anc[1].anchor = 77;
        f.objects[0].flags = static_cast<uint8_t>(f.objects[0].flags & ~render::kSnapContained);  // object 11 drawn again
        builder.build(f, models, fg, bg);
        st = sync_sim_frame(at, f, table, models, builder, nullptr, nullptr, anc);
        CHECK(st.world == 1);
        // the anchor's gate applies: a contained anchor hides its effect too
        f.objects[0].flags = static_cast<uint8_t>(f.objects[0].flags | render::kSnapContained);
        builder.build(f, models, fg, bg);
        CHECK(sync_sim_frame(at, f, table, models, builder, nullptr, nullptr, anc).world == 0);
        f.objects[0].flags = static_cast<uint8_t>(f.objects[0].flags & ~render::kSnapContained);
        builder.build(f, models, fg, bg);
        st = sync_sim_frame(at, f, table, models, builder, nullptr, nullptr, anc);
        bool found = false;
        pw.for_each([&](uint32_t, const SystemState& s) {
            const auto t = s.cur.translation();
            found = found || (t.x == 1105.0f && t.y == -3.0f && t.z == 2.0f);
        });
        CHECK(found);
    }
    std::printf("sim world effects: OK\n");
}

// OI render / Int-final: Lua Attach_Particle_Effect requests (lua::ParticleEffectRequest-shaped records) -> snapshot_lua_effects
// -> SimSnapshot -> interpolate -> sync_sim_frame: one system per request, at the named bone, kept while the request and the
// object stay listed, released with the object. Render-side only (the sim CRC with particles on / off: test_sim).
struct FakeLuaRequest {
    uint32_t frame = 0, seq = 0;
    int32_t object = 0, type = -1;
    std::string type_name, bone;
};

static void test_sim_lua_effects() {
    std::string err;
    const fs::path dir = fs::temp_directory_path() / "alamo_render_particles_tests_lua";
    std::error_code ec;
    remove_all_long(dir, ec);
    const auto w = render::make_synthetic_sim_world(path_to_utf8(dir), &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Space);
    const objects::TypeIndex frig = w->types.resolve_name("Sim_Frigate");
    std::shared_ptr<assets::ModelAsset> asset;
    render::GpuModel model = fake_model(asset, {});  // bones ROOT, B1 (+10 on x), no proxies: only the Lua effects make systems
    ProxyBoxModels models;
    models.model = &model;
    models.table = &table;
    render::SimInstanceBuilder builder(table);
    ParticleLibrary lib;
    for (const SystemPtr& p : synthetic_systems()) lib.add(p);
    ParticleWorld pw(1u << 18);
    pw.set_throttle(false);
    ProxyAttachments at(pw, lib);
    std::vector<render::Instance> fg, bg;
    auto make_snapshot = [&](std::initializer_list<objects::ObjectId> ids, const std::vector<FakeLuaRequest>& reqs) {
        render::SimSnapshot s;
        for (objects::ObjectId id : ids) {
            render::SnapshotObject o;
            o.id = id;
            o.type = frig;
            o.position = {static_cast<float>(id) * 100.0f, 0, 0};
            s.objects.push_back(o);
        }
        render::append_snapshot_effects(s, render::snapshot_lua_effects(reqs, table, 2));  // since 2: frame 1 belongs to another mode
        render::InterpolatedFrame f;
        render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s), 1.0f, render::InterpMode::Smooth, f);
        return f;
    };
    auto live_systems = [&]() {
        uint32_t n = 0;
        pw.for_each([&](uint32_t, const SystemState&) { ++n; });
        return n;
    };
    auto sync = [&](const render::InterpolatedFrame& f) {
        builder.build(f, models, fg, bg);
        return sync_sim_frame(at, f, table, models, builder);
    };
    std::vector<FakeLuaRequest> reqs = {{1, 0, 10, -1, "SYN_SMOKE", ""},      // before the battle: dropped
                                        {5, 1, 10, -1, "SYN_SMOKE", ""},      // object 10, root
                                        {6, 2, 10, -1, "SYN_FIRE", "B1"},     // object 10, bone B1
                                        {7, 3, 11, -1, "SYN_SMOKE", "NOPE"},  // unknown bone: the root
                                        {8, 4, 12, -1, "SYN_SMOKE", ""},      // object 12 is not in the snapshot
                                        {9, 5, 10, -1, "P_MISSING", ""}};     // not a particle file
    render::InterpolatedFrame f = make_snapshot({10, 11}, reqs);
    CHECK(f.current().effects.size() == 4 && f.current().effects[0].lua_seq == 2 && f.current().effects[0].bone.empty());  // seq + 1; object 12 and frame 1 dropped
    SimAttachStats st = sync(f);
    pw.update(ParticleWorld::tick_delta(1));
    std::printf("sim lua effects: %u lua, %u at a bone, %u missing, %u systems\n", st.lua, st.lua_bones, st.attached_missing,
                pw.stats().systems);
    CHECK(st.lua == 3 && st.lua_bones == 1 && st.attached == 3 && st.attached_missing == 1 && pw.stats().systems == 3);
    CHECK(live_systems() == 3 && st.synced == 2);
    // Positions in creation order: object 10 root, object 10 at B1 (the bone offset = 10 x type scale), object 11 root.
    std::vector<assets::Float3> pos;
    pw.for_each([&](uint32_t, const SystemState& s) { pos.push_back(s.cur.translation()); });
    CHECK(pos.size() == 3);
    if (pos.size() == 3) {
        const float scale = table[frig].scale;
        const float dx = pos[1].x - pos[0].x, dy = pos[1].y - pos[0].y, dz = pos[1].z - pos[0].z;
        CHECK(std::fabs(std::sqrt(dx * dx + dy * dy + dz * dz) - 10.0f * scale) < 1e-3f);
        CHECK(pos[0].x == 1000.0f && pos[2].x == 1100.0f);
    }
    // Same requests next frame: the systems are kept (not recreated, nothing released).
    st = sync(make_snapshot({10, 11}, reqs));
    CHECK(st.lua == 3 && at.stats().released == 0 && live_systems() == 3);
    // A request that leaves the list releases only its system.
    reqs.erase(reqs.begin() + 2);
    st = sync(make_snapshot({10, 11}, reqs));
    CHECK(st.lua == 2 && at.stats().released == 1 && live_systems() == 2);
    // Object 10 dies (leaves the snapshot): its Lua systems go with it, object 11's stays.
    st = sync(make_snapshot({11}, reqs));
    CHECK(st.lua == 1 && at.stats().released == 1 && live_systems() == 1);
    // A garrisoned object (kSnapContained) keeps no systems.
    f = make_snapshot({11}, reqs);
    f.objects[0].flags = static_cast<uint8_t>(f.objects[0].flags | render::kSnapContained);
    st = sync(f);
    CHECK(st.lua == 0 && live_systems() == 0);
    // Nothing left in the world after the last object is gone.
    st = sync(make_snapshot({}, reqs));
    CHECK(st.lua == 0 && live_systems() == 0);
    std::printf("sim lua effects: OK\n");
}
#endif

// #1061 (legacy docs/re/WEATHER_VISUALS.md §1, 0x163c40 [H]): the weather intensity (the system's Detail scalar) switches a
// weather emitter's slots on and off at any time: a scenario that opens CLEAR (intensity 0) and rains later fills the slots
// that turn on, a lower intensity kills the particles of the slots that turn off (cleared on the GPU), and the system stays
// in the world while it has nothing to show. Its particles draw around the camera, so the draw never culls it by bounds.
static void test_weather_emitter() {
    const float d = ParticleWorld::tick_delta(1);
    EmitterDef e = basic_emitter(100, 1.0f);
    e.weather = true;
    e.weather_cube_size = 200.0f;
    ParticleWorld w(1u << 16);
    w.set_throttle(false);
    w.set_record_packets(true);
    const auto h = w.create(one(e, "RAIN"), {});
    auto detail = [&](float v) { w.set_scalar(h, SystemScalar::Detail, std::span<const float>(&v, 1), 0.0f); };
    detail(0.0f);  // CLEAR
    for (int t = 0; t < 10; ++t) w.update(d);
    CHECK(w.valid(h) && live(w, h) == 0);
    w.take_packets();
    detail(0.5f);  // RAIN 0.5
    w.update(d);
    CHECK(live(w, h) == 50);
    detail(1.0f);
    w.update(d);
    CHECK(live(w, h) == 100);
    for (int t = 0; t < 100; ++t) w.update(d);  // weather particles wrap their age: none dies
    CHECK(live(w, h) == 100 && w.system(h)->emitters[0].died == 0);
    w.take_packets();
    detail(0.25f);
    CHECK(live(w, h) == 25);  // the slots that turned off lost their particles at once
    w.update(d);
    const std::vector<UpdatePacket> pk = w.take_packets();
    uint32_t cleared = 0;
    for (const UpdatePacket& p : pk)
        for (const ClearRange& c : p.clears) cleared += c.count;
    CHECK(live(w, h) == 25 && cleared == 75);
    CHECK(ParticleWorld::camera_relative(*w.system(h)));
    detail(0.0f);
    w.update(d);
    CHECK(w.valid(h) && live(w, h) == 0 && !ParticleWorld::camera_relative(*w.system(h)));
    // an ordinary emitter is culled by its bounds as before
    const auto o = w.create(one(basic_emitter(10, 1.0f)), {});
    w.update(d);
    CHECK(live(w, o) > 0 && !ParticleWorld::camera_relative(*w.system(o)));
}

// #1375 (0x168ac0 / 0x164690 [H], particle_kite.hpp): P_RAIN_MED00-like values - s 0.5, tail 33, v (0, 0, -300), a
// point velocity shape (D 300). Horizontal camera: the triangle's base is symmetric about the particle and 2s wide, the
// tail runs up behind the fall with k = 34 at |v_perp| = D and 17.5 at 150; looking straight down k = 1. The spawn scale
// 1 + r stays in [1 - R, 1 + R].
static void test_tail_kite() {
    auto near1 = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
    EmitterDef e = basic_emitter(10, 1.0f);
    e.has_tail = true;
    e.tail_size = 33.0f;
    e.velocity.kind = 0;
    e.velocity.point[2] = -300.0f;
    CHECK(near1(tail_bound(e), 300.0f));
    EmitterDef g = e;
    g.acceleration[0] = 3.0f;
    g.acceleration[1] = 4.0f;
    g.gravity = -2.0f;
    CHECK(near1(tail_bound(g), 303.0f));  // |a| 5 + gravity (signed) -2
    g.inherit_velocity = true;
    CHECK(tail_bound(g) == kTailBoundInherit);
    CHECK(near1(tail_scale(300.0f, 33.0f, 300.0f), 34.0f) && near1(tail_scale(150.0f, 33.0f, 300.0f), 17.5f));
    CHECK(near1(tail_scale(600.0f, 33.0f, 300.0f), 34.0f) && tail_scale(0.0f, 33.0f, 0.0f) == 1.0f);
    const assets::Float3 fwd{0, 1, 0}, right{1, 0, 0};  // horizontal camera looking along +y
    const TailKite t = tail_kite({0, 0, -300}, fwd, right, 0.5f, 33.0f, tail_bound(e), true);
    CHECK(near1(t.k, 34.0f));
    const assets::Float3 a = t.corner[1], b = t.corner[2];
    CHECK(near1(a.x + b.x, 0.0f) && near1(a.y + b.y, 0.0f) && near1(a.z + b.z, 0.0f));  // symmetric about P
    CHECK(near1(std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)), 1.0f));  // 2s
    CHECK(near1(a.z, 0.0f) && near1(t.corner[0].x, 0.0f) && near1(t.corner[0].z, 17.0f));  // tail 34 x 0.5 straight up
    const TailKite half = tail_kite({0, 0, -150}, fwd, right, 0.5f, 33.0f, 300.0f, true);
    CHECK(near1(half.k, 17.5f) && near1(half.corner[0].z, 8.75f));
    const TailKite top = tail_kite({0, 0, -300}, {0, 0, -1}, right, 0.5f, 33.0f, 300.0f, true);
    CHECK(near1(top.k, 1.0f) && near1(top.corner[0].x, -0.5f));  // no motion in the camera plane: dir = the right axis
    const TailKite quad = tail_kite({0, 0, -300}, fwd, right, 0.5f, 33.0f, 300.0f, false);
    CHECK(near1(quad.corner[2].z, -0.5f) && near1(quad.corner[1].x, -quad.corner[3].x));  // the front, the two sides
    // Spawn scale: 1 + r, r uniform in [-R, R].
    float lo = 10.0f, hi = -10.0f;
    for (int i = 0; i < 1000; ++i) {
        const float f = random_scale_factor(0.4f, static_cast<float>(i) / 1000.0f);
        lo = std::min(lo, f);
        hi = std::max(hi, f);
    }
    CHECK(near1(lo, 0.6f) && hi < 1.4f && hi > 1.399f && random_scale_factor(0.0f, 0.7f) == 1.0f);
    // The culling reach pads the largest size by 1 + R.
    auto reach = [](float r) {
        SystemDef s;
        EmitterDef x = basic_emitter(10, 1.0f, 4.0f);
        x.random_scale = r;
        s.emitters = {x};
        finalize_system(s);
        return s.emitters[0].reach;
    };
    CHECK(near1(reach(0.5f) - reach(0.0f), 2.0f));
}

// #1098 (StarWarsG.exe 0x140168ac0, read in the disassembly [H]): the fade of a weather particle. The distance is
// |c - (w - c)| = |2c - w| (c the cube centre, w the particle's wrapped offset from it); the factor is 0 below the start,
// (d - start) / length over the ramp, else 1 (also with length 0); blend 1 / 4 scale RGB, 2 / 5 / 7 alpha, the rest nothing.
static void test_weather_fade() {
    auto near1 = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
    CHECK(weather_fade_factor(0.0f, 0.0f, 300.0f) == 0.0f);
    CHECK(near1(weather_fade_factor(150.0f, 0.0f, 300.0f), 0.5f));
    CHECK(weather_fade_factor(300.0f, 0.0f, 300.0f) == 1.0f && weather_fade_factor(5000.0f, 0.0f, 300.0f) == 1.0f);
    CHECK(weather_fade_factor(50.0f, 100.0f, 300.0f) == 0.0f && weather_fade_factor(50.0f, 100.0f, 0.0f) == 0.0f);
    CHECK(near1(weather_fade_factor(250.0f, 100.0f, 300.0f), 0.5f));
    CHECK(weather_fade_factor(100.0f, 100.0f, 0.0f) == 1.0f);
    CHECK(weather_fade_factor(0.0f, 0.0f, 0.0f) == 1.0f);  // rain and ash (0 / 0) never fade
    CHECK(near1(weather_fade_distance({0, 0, 0}, {100, 0, 0}), 100.0f));
    CHECK(near1(weather_fade_distance({1000, 0, 0}, {100, 0, 0}), 1900.0f));
    CHECK(near1(weather_fade_distance({0, 150, 200}, {0, 0, 0}), 500.0f));
    EmitterDef e = basic_emitter(10, 1.0f);
    e.weather_fade_start = 0.0f;
    e.weather_fade_length = 300.0f;
    CHECK(near1(weather_fade(e, 75.0f), 0.25f));
    const WeatherFadeChannel want[12] = {WeatherFadeChannel::None, WeatherFadeChannel::Rgb, WeatherFadeChannel::Alpha,
                                         WeatherFadeChannel::None, WeatherFadeChannel::Rgb, WeatherFadeChannel::Alpha,
                                         WeatherFadeChannel::None, WeatherFadeChannel::Alpha, WeatherFadeChannel::None,
                                         WeatherFadeChannel::None, WeatherFadeChannel::None, WeatherFadeChannel::None};
    for (uint32_t m = 0; m < 12; ++m) CHECK(weather_fade_channel(m) == want[m]);
}

// #2282: a glow the HUD draws itself. One additive particle every 0.75 s that lives 2 s, as p_hero_empire_fx.alo.
void test_still_particles() {
    SystemDef s;
    EmitterDef e = basic_emitter(1, 2.0f, 45.0f);
    e.blend_mode = 1;
    e.use_bursts = true;
    e.burst_delay = 0.75f;
    e.particles_per_burst = 1;
    e.texture_cells = 4;
    e.tracks[kScale] = resample_track(45.0f, 75.0f, 0, {}, false);
    e.tracks[kTexture] = resample_track(3.0f, 3.0f, 0, {}, false);
    s.emitters = {e, basic_emitter(10, 1.0f)};  // the second one is not additive
    s.emitters[1].blend_mode = 2;
    finalize_system(s);
    CHECK(still_particles(s, 0.0).size() == 1);
    const auto live = still_particles(s, 1.6);  // born at 0, 0.75 and 1.5
    CHECK(live.size() == 3 && live[0].emitter == &s.emitters[0]);
    CHECK(live.size() == 3 && live[0].size > live[1].size && live[1].size > live[2].size && live[0].size < 75.0f && live[2].size >= 45.0f);
    CHECK(!live.empty() && live[0].u0 == 0.5f && live[0].v0 == 0.5f && live[0].u1 == 1.0f && live[0].v1 == 1.0f);
    const auto late = still_particles(s, 3600.1);
    CHECK(late.size() == 2 || late.size() == 3);
    s.emitters[0].burst_count = 2;
    CHECK(still_particles(s, 1.6).size() == 2 && still_particles(s, 60.0).empty());
}

// #2269: discard_packets() drops queued updates while preserving pending GPU range clears, and stationary /
// object-space emitters keep accurate bounds() across many updates without growing EmitterState::Trail::ring.
static void test_discard_packets_and_trails() {
    const float d = ParticleWorld::tick_delta(1);
    {   // discard_packets(): preserves clears from discarded packets for the next take_packets().
        ParticleWorld w(1u << 16);
        w.set_throttle(false);
        w.set_record_packets(true);
        const auto h1 = w.create(one(basic_emitter(20, 1.0f)), {});
        const uint32_t b1 = w.system(h1)->emitters[0].base;
        const uint32_t p1 = w.system(h1)->emitters[0].pool;
        for (int i = 0; i < 3; ++i) w.update(d);
        const auto h2 = w.create(one(basic_emitter(10, 1.0f)), {});
        const uint32_t b2 = w.system(h2)->emitters[0].base;
        const uint32_t p2 = w.system(h2)->emitters[0].pool;
        w.update(d);
        w.discard_packets();
        // Immediate take_packets() after discard_packets(): no queued update packets remain, only the preserved clears.
        const std::vector<UpdatePacket> pk0 = w.take_packets();
        CHECK(pk0.size() == 1 && pk0[0].d == 0.0f && pk0[0].emitters.empty() && pk0[0].spawns.empty());
        CHECK(pk0[0].clears.size() == 2 &&
              pk0[0].clears[0].base == b1 && pk0[0].clears[0].count == p1 &&
              pk0[0].clears[1].base == b2 && pk0[0].clears[1].count == p2);
        // Without new clears, discard_packets() drops all queued packets cleanly.
        for (int i = 0; i < 5; ++i) w.update(d);
        w.discard_packets();
        CHECK(w.take_packets().empty());
        // With a subsequent update(), preserved clears attach to that next packet (and discarded updates stay gone).
        const auto h3 = w.create(one(basic_emitter(15, 1.0f)), {});
        const uint32_t b3 = w.system(h3)->emitters[0].base;
        const uint32_t p3 = w.system(h3)->emitters[0].pool;
        for (int i = 0; i < 3; ++i) w.update(d);
        w.discard_packets();
        w.update(d);
        const std::vector<UpdatePacket> pk2 = w.take_packets();
        CHECK(pk2.size() == 1 && std::fabs(pk2[0].d - d) < 1e-6f &&
              pk2[0].clears.size() == 1 && pk2[0].clears[0].base == b3 && pk2[0].clears[0].count == p3);
    }
    {   // Stationary world-space and moving object-space emitters keep accurate bounds() with 0 Trail::ring growth.
        auto near1 = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
        ParticleWorld w(1u << 16);
        w.set_throttle(false);

        EmitterDef e_stat = basic_emitter(10, 1.5f, 4.0f);
        e_stat.object_space = false;
        assets::Mat3x4 t_stat;
        t_stat.m[0][3] = 10.0f;
        t_stat.m[1][3] = 20.0f;
        t_stat.m[2][3] = 30.0f;
        const auto h_stat = w.create(one(e_stat, "SYN_STAT"), t_stat);

        EmitterDef e_obj = basic_emitter(10, 1.5f, 4.0f);
        e_obj.object_space = true;
        assets::Mat3x4 t_obj;
        const auto h_obj = w.create(one(e_obj, "SYN_OBJ"), t_obj);

        EmitterDef e_mov = basic_emitter(10, 1.0f, 4.0f);
        e_mov.object_space = false;
        assets::Mat3x4 t_mov;
        const auto h_mov = w.create(one(e_mov, "SYN_MOV"), t_mov);

        for (int step = 1; step <= 150; ++step) {
            t_obj.m[0][3] = static_cast<float>(step) * 5.0f;
            w.set_transform(h_obj, t_obj);
            t_mov.m[0][3] = static_cast<float>(step) * 2.0f;
            w.set_transform(h_mov, t_mov);
            w.update(d);
        }

        const SystemState* s_stat = w.system(h_stat);
        CHECK(s_stat && s_stat->emitters[0].live > 0);
        if (s_stat) {
            const EmitterState& es = s_stat->emitters[0];
            CHECK(es.trail.has_inline && es.trail.size() == 1 && es.trail.ring.empty() && es.trail.ring.capacity() == 0);
            const Aabb box = w.bounds(*s_stat);
            const float r = es.def->reach;
            CHECK(near1(box.min.x, 10.0f - r) && near1(box.max.x, 10.0f + r) &&
                  near1(box.min.y, 20.0f - r) && near1(box.max.y, 20.0f + r) &&
                  near1(box.min.z, 30.0f - r) && near1(box.max.z, 30.0f + r));
        }

        const SystemState* s_obj = w.system(h_obj);
        CHECK(s_obj && s_obj->emitters[0].live > 0);
        if (s_obj) {
            const EmitterState& eo = s_obj->emitters[0];
            CHECK(eo.trail.empty() && eo.trail.ring.empty() && eo.trail.ring.capacity() == 0);
            const Aabb box = w.bounds(*s_obj);
            const float r = eo.def->reach;
            const float cur_x = 150.0f * 5.0f;
            CHECK(near1(box.min.x, cur_x - r) && near1(box.max.x, cur_x + r) &&
                  near1(box.min.y, -r) && near1(box.max.y, r));
        }

        const SystemState* s_mov = w.system(h_mov);
        CHECK(s_mov && s_mov->emitters[0].live > 0);
        if (s_mov) {
            const EmitterState& em = s_mov->emitters[0];
            CHECK(em.trail.size() > 1 && em.trail.size() <= 16);  // bounded to lifetime window
            const Aabb box = w.bounds(*s_mov);
            const float r = em.def->reach;
            const float cur_x = 150.0f * 2.0f;
            CHECK(box.min.x < cur_x - r - 10.0f && near1(box.max.x, cur_x + r));
        }
    }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    log::set_min_level(log::Level::Error);
    const std::string src_dir = ALAMO_RENDER_SOURCE_DIR;
    if (alamo::test::run_synthetic_part()) {
        test_names_pools();
        test_timing();
        test_throttle();
        test_parallel_update();
        test_weather_emitter();  // #1061
        test_weather_fade();     // #1098
        test_tail_kite();        // #1375
        test_attach();
        test_shape_kind5();  // #1215
        test_spawn_sources();
        test_track_resample();  // #1328
        test_still_particles();
        test_discard_packets_and_trails();  // #2269
        test_bump();
#if defined(ALAMO_PARTICLES_HAVE_SIM)
        test_sim();
        test_sim_effects();
        test_sim_engine_glow();  // #76 t01
        test_sim_lua_effects();
#else
        std::printf("sim: alamo_render_sim not configured, skipped\n");
#endif
    }
    if (alamo::test::run_retail_part()) test_real_data();
    if (alamo::test::run_vulkan_part()) test_gpu(src_dir);
    if (g_fail) std::printf("%d FAILED\n", g_fail);
    else std::printf("all particle tests passed\n");
    return g_fail ? 1 : 0;
}
