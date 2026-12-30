// alamo_render_anim tests (R3 render side). Needs ALAMO_FOC_DATA (real models and clips); skipped without it.
//   * skeleton consistency: alamo_anim's skeleton (formats ALO parse) == alamo_assets' (the renderer's inverse
//     bind palettes) in bone count, parents and bind-local bits, for every land model with clips that is used;
//   * SimAnimDriver over real types: 48 objects (half of them moving), 240 ticks: digests and every pose
//     identical for serial and 4 / 15 job workers; poses change over time; move and idle plays happen;
//   * GPU (alamo_render built with the R1 sim view): alamo_render --sim-headless-check with unit animation on
//     for a land and a space map: per-tick CRC rendering on == off, 0 validation messages, PNGs in logs/.
#include <algorithm>
#include <array>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "alamo/assets/model.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/render/anim/anim_pose_cache.hpp"
#include "alamo/render/anim/sim_anim_driver.hpp"
#include "alamo/test/support.hpp"
#ifdef ALAMO_RENDER_ANIM_HAVE_JOBS
#include "alamo/jobs/job_system.hpp"
#endif
#ifdef ALAMO_RENDER_ANIM_HAVE_VFS
#include "alamo/vfs/vfs.hpp"
#endif

namespace {

using ::alamo::test::g_fail;

using namespace alamo;

#ifdef ALAMO_RENDER_ANIM_HAVE_VFS
struct RunResult {
    std::vector<uint64_t> digests;
    std::vector<std::vector<uint8_t>> poses;  // per tick, all objects' pose bytes concatenated
    uint32_t idle = 0, move = 0, posed = 0;
    bool cache_ok = true;
};

RunResult run_driver(const FileProvider& files, const objects::GameObjectTypes& types, const std::vector<objects::TypeIndex>& picked,
                     const ParallelFor& pf) {
    RunResult out;
    out.digests.reserve(241);
    out.poses.reserve(241);
    render::SimAnimDriver d(files, types, objects::ModeKind::Land);
    std::vector<render::AnimDriverObject> objs;
    objs.reserve(48);
    for (size_t i = 0; i < 48; ++i) objs.push_back({static_cast<objects::ObjectId>(10 + i * 3), picked[i % picked.size()], {}});
    size_t expected_bytes = 0;
    for (uint64_t tick = 0; tick <= 240; ++tick) {
        for (size_t i = 0; i < objs.size(); ++i)
            if (i % 2 == 0 && (tick / 60) % 2 == 0) objs[i].position.x += 1.5f;  // moves 60 ticks, stops 60 ticks
        d.update(tick, objs, pf);
        out.digests.push_back(d.digest());
        std::vector<uint8_t> bytes;
        bytes.reserve(expected_bytes);
        for (const auto& o : objs) {
            const anim::AnimModel* m = d.world().model(o.id);
            if (!m) continue;
            const auto p = d.pose(o.id, m->skeleton.size());
            const size_t n = p.size_bytes();
            if (n > 0) {
                const size_t off = bytes.size();
                bytes.resize(off + n);
                std::memcpy(bytes.data() + off, p.data(), n);
            }
        }
        expected_bytes = std::max(expected_bytes, bytes.size());
        out.poses.push_back(std::move(bytes));
        if (tick % 60 == 30) {  // AnimPoseCache over the same world: equal poses, pure getter (repeat calls identical)
            render::AnimPoseCache c;
            c.update(&d.world(), pf);
            for (const auto& o : objs) {
                const anim::AnimModel* m = d.world().model(o.id);
                if (!m) continue;
                const auto p1 = c.pose(o.id, m->skeleton.size()), p2 = c.pose(o.id, m->skeleton.size());
                const auto pd = d.pose(o.id, m->skeleton.size());
                out.cache_ok = out.cache_ok && p1.data() == p2.data() && p1.size() == pd.size() &&
                               (p1.empty() || std::memcmp(p1.data(), pd.data(), p1.size_bytes()) == 0);
            }
            out.cache_ok = out.cache_ok && c.stats().posed == d.stats().posed;
        }
    }
    out.idle = d.stats().idle_plays;
    out.move = d.stats().move_plays;
    out.posed = d.stats().posed;
    return out;
}

#if defined(ALAMO_RENDER_APP) && defined(ALAMO_RENDER_APP_HAS_SIM)
struct AppRun {
    std::string cmd;
    std::string output;
    int rc = -1;
};

AppRun run_app_captured(const std::string& args) {
    AppRun res;
    res.cmd = std::string("\"") + ALAMO_RENDER_APP + "\" " + args;
    const std::string popen_cmd = "\"" + res.cmd + " 2>&1\"";
    res.cmd = "\"" + res.cmd + "\"";  // cmd.exe strips the outer quotes
    FILE* pipe = _wpopen(alamo::host_wide(popen_cmd).c_str(), L"rt");
    if (!pipe) {
        res.rc = -1;
        return res;
    }
    char buf[4096];
    while (const size_t n = std::fread(buf, 1, sizeof buf, pipe)) res.output.append(buf, n);
    res.rc = _pclose(pipe);
    return res;
}
#endif

void test_real_data() {
    const char* root = std::getenv("ALAMO_FOC_DATA");
    if (!root || !*root) {
        std::printf("real data: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    if (!files) {
        std::printf("FAIL VFS: %s\n", err.c_str());
        ++g_fail;
        return;
    }
    objects::ObjectTypeDatabase db;
    objects::GameObjectTypes types;
    if (!db.load(*files) || !types.build(db, files.get())) {
        std::printf("FAIL object types\n");
        ++g_fail;
        return;
    }
    // Land types with a bound idle clip and a move clip (infantry / vehicles), first 12 distinct models in type order.
    std::vector<objects::TypeIndex> picked;
    std::vector<std::string> picked_models;
    anim::ClipCache cache;
    for (objects::TypeIndex t = 0; t < types.size() && picked.size() < 12; ++t) {
        const anim::TypeAnimParams p = anim::type_anim_params(types, t, objects::ModeKind::Land);
        if (p.model.empty()) continue;
        bool dup = false;
        for (const auto& s : picked_models) dup = dup || s == p.model;
        if (dup) continue;
        anim::AnimModel m;
        if (!anim::load_anim_model(*files, p.model, p.anim_override, m, &cache)) continue;
        const anim::ClipRef* idle = m.clip(anim::kAnimIdle, 0);
        if (!idle || !idle->bound || m.variant_count(anim::kAnimMove) == 0) continue;
        // Skeleton consistency with the renderer's asset.
        assets::ModelAsset asset;
        if (!assets::load_model(*files, p.model, asset)) continue;
        const assets::Skeleton& s = asset.skeleton;
        bool same = s.size() == m.skeleton.size();
        for (size_t b = 0; same && b < s.size(); ++b)
            same = s.parents[b] == m.skeleton.parents[b] && std::memcmp(&s.bind_local[b], &m.skeleton.bind_local[b], sizeof(assets::Mat3x4)) == 0 &&
                   s.billboard_mode[b] == m.skeleton.billboard_mode[b];
        if (!same) std::printf("  skeleton mismatch anim vs assets: %s\n", p.model.c_str());
        CHECK(same);
        picked.push_back(t);
        picked_models.push_back(p.model);
    }
    std::printf("real data: %zu animated land types picked:", picked.size());
    for (const auto& s : picked_models) std::printf(" %s", s.c_str());
    std::printf("\n");
    CHECK(picked.size() >= 4);
    if (picked.empty()) return;

#ifdef ALAMO_RENDER_ANIM_HAVE_JOBS
    // Run serial and 4-worker drivers concurrently, then 15-worker; check and print in exact serial -> 4 -> 15 order.
    RunResult r4;
    std::thread t4([&] {
        jobs::JobSystem js4(jobs::JobSystemConfig{4});
        r4 = run_driver(*files, types, picked, jobs::make_parallel_for(js4));
    });
#endif
    const RunResult ref = run_driver(*files, types, picked, serial_for);
#ifdef ALAMO_RENDER_ANIM_HAVE_JOBS
    t4.join();
#endif
    size_t changes = 0;
    for (size_t i = 1; i < ref.poses.size(); ++i) changes += ref.poses[i] != ref.poses[i - 1] ? 1u : 0u;
    std::printf("driver serial: %u posed objects, %u idle plays, %u move plays, pose changed on %zu of %zu ticks, final digest %016" PRIx64 "\n", ref.posed,
                ref.idle, ref.move, changes, ref.poses.size() - 1, ref.digests.back());
    CHECK(ref.posed > 0 && ref.move > 0 && ref.idle > 0 && changes > 200);
    std::printf("AnimPoseCache over the driver's world: %s\n", ref.cache_ok ? "same poses, pure getter" : "DIFFERS");
    CHECK(ref.cache_ok);
#ifdef ALAMO_RENDER_ANIM_HAVE_JOBS
    {
        const bool same4 = r4.digests == ref.digests && r4.poses == ref.poses;
        std::printf("driver %2d workers: digests + poses %s\n", 4, same4 ? "identical" : "DIFFER");
        CHECK(same4);
    }
    {
        jobs::JobSystem js15(jobs::JobSystemConfig{15});
        const RunResult r15 = run_driver(*files, types, picked, jobs::make_parallel_for(js15));
        const bool same15 = r15.digests == ref.digests && r15.poses == ref.poses;
        std::printf("driver %2d workers: digests + poses %s\n", 15, same15 ? "identical" : "DIFFER");
        CHECK(same15);
    }
#endif

    // GPU: the render app with unit animation on (CRC on == off, 0 validation messages, PNG).
#if defined(ALAMO_RENDER_APP) && defined(ALAMO_RENDER_APP_HAS_SIM)
    const std::string logs = ::alamo::test::artifact_dir();
    const std::string anim_png = logs + "/render_anim_byss_closeup.png";
    const std::string bind_png = logs + "/render_anim_byss_closeup_bindpose.png";
    struct AppSpec {
        std::string args;
        const char* exit_label;
    };
    const std::array<AppSpec, 6> specs = {{
        {"--sim-headless-check --map _LAND_PLANET_BYSS_KIDNAPPING --ticks 90 --png \"" + logs + "/render_anim_byss_land.png\"",
         "alamo_render land check"},
        {"--sim-headless-check --map _SPACE_PLANET_CORELLIA_PIRACY --ticks 90 --png \"" + logs + "/render_anim_corellia_space.png\"",
         "alamo_render space check"},
        // Close-up of an animated unit, animated vs bind pose at the same tick: the images must differ (the pose
        // reaches the GPU skinning path).
        {"--sim-headless-check --map _LAND_PLANET_BYSS_KIDNAPPING --ticks 75 --anim-focus 90 --png \"" + anim_png + "\"", nullptr},
        {"--sim-headless-check --map _LAND_PLANET_BYSS_KIDNAPPING --ticks 75 --anim-focus 90 --no-anim --png \"" + bind_png + "\"", nullptr},
        // Sim-owned animation (the default above) with the opt-in "anim" CRC system + particles, and the fallback driver for
        // hosts without a SimAnimation: per-tick CRC rendering on == off in both, 0 validation messages.
        {"--sim-headless-check --map _LAND_PLANET_BYSS_KIDNAPPING --ticks 90 --anim-crc --expect-particles --anim-focus 160 --png \"" + logs +
             "/render_sim_anim_simowned_byss.png\"",
         "alamo_render land check (sim-owned anim, \"anim\" CRC)"},
        {"--sim-headless-check --map _LAND_PLANET_BYSS_KIDNAPPING --ticks 60 --no-sim-anim --expect-particles",
         "alamo_render land check (fallback driver)"},
    }};
    std::array<AppRun, 6> results;
    std::atomic<size_t> next_job{0};
    constexpr size_t kWorkers = 3;
    std::vector<std::thread> workers;
    workers.reserve(kWorkers);
    for (size_t w = 0; w < kWorkers; ++w) {
        workers.emplace_back([&] {
            for (;;) {
                const size_t i = next_job.fetch_add(1, std::memory_order_relaxed);
                if (i >= specs.size()) break;
                results[i] = run_app_captured(specs[i].args);
            }
        });
    }
    for (auto& th : workers) th.join();
    for (size_t i = 0; i < specs.size(); ++i) {
        std::printf("running: %s\n", results[i].cmd.c_str());
        if (!results[i].output.empty()) std::fwrite(results[i].output.data(), 1, results[i].output.size(), stdout);
        if (specs[i].exit_label) std::printf("%s exit %d\n", specs[i].exit_label, results[i].rc);
        std::fflush(stdout);
        CHECK(results[i].rc == 0);
        if (i == 3) {
            std::vector<uint8_t> a, b;
            CHECK(read_host_file(anim_png, a) && read_host_file(bind_png, b) && !a.empty() && !b.empty());
            std::printf("close-up animated vs bind pose PNGs: %s\n", a != b ? "differ" : "IDENTICAL");
            CHECK(a != b);
        }
    }
#else
    std::printf("GPU: alamo_render without the R1 sim view, skipped\n");
#endif
}
#endif

}  // namespace

int main() {
#ifdef ALAMO_RENDER_ANIM_HAVE_VFS
    if (::alamo::test::run_retail_vulkan_part()) test_real_data();
#else
    if (::alamo::test::run_retail_vulkan_part()) std::printf("engine/vfs not configured, skipped\n");
#endif
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("all render anim tests passed\n");
    return 0;
}
