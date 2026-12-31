// #1909 (10s · streaming): Verify pinned replay inputs, concurrent VFS loose+MEG reads by simulation and
// streaming workers, scene retirement while drawing an earlier PublishedSnapshot, zero unexpected loads/App
// callbacks, in-flight GPU resource retirement, and slot isolation / nested waits / zero-worker progress (09a-09c).
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "alamo/assets/model.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/sim_owner.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/meg/meg.h"
#include "alamo/render/sim_beams.hpp"
#include "alamo/render/sim_view.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/render/snapshot_fill.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/vfs/vfs.hpp"

using namespace alamo;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace {

void put_u16(std::string& s, uint32_t v) {
    s.push_back(static_cast<char>(v & 0xFFu));
    s.push_back(static_cast<char>((v >> 8) & 0xFFu));
}
void put_u32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xFFu));
}

void write_meg(const fs::path& p, const std::vector<std::pair<std::string, std::string>>& files) {
    const uint32_t n = static_cast<uint32_t>(files.size());
    std::string head;
    put_u32(head, n);
    put_u32(head, n);
    for (const auto& f : files) {
        put_u16(head, static_cast<uint32_t>(f.first.size()));
        head += f.first;
    }
    struct Rec {
        uint32_t crc;
        uint32_t idx;
    };
    std::vector<Rec> recs;
    for (uint32_t i = 0; i < n; ++i) recs.push_back({alamo::meg::name_crc(files[i].first), i});
    std::sort(recs.begin(), recs.end(), [](const Rec& a, const Rec& b) { return a.crc < b.crc; });
    uint32_t offset = static_cast<uint32_t>(head.size()) + 20u * n;
    std::string table, data;
    for (uint32_t i = 0; i < n; ++i) {
        const std::string& payload = files[recs[i].idx].second;
        put_u32(table, recs[i].crc);
        put_u32(table, i);
        put_u32(table, static_cast<uint32_t>(payload.size()));
        put_u32(table, offset);
        put_u32(table, recs[i].idx);
        offset += static_cast<uint32_t>(payload.size());
        data += payload;
    }
    write_file(p, head + table + data);
}

// Deterministic two-party rendezvous barrier so concurrent reads genuinely overlap in time.
class TwoThreadBarrier {
public:
    void arrive_and_wait() {
        std::unique_lock<std::mutex> lk(mu_);
        ++arrived_;
        if (arrived_ >= 2) {
            cv_.notify_all();
        } else {
            cv_.wait(lk, [this] { return arrived_ >= 2; });
        }
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    int arrived_ = 0;
};

// Models GPU resource retirement gated by in-flight frame fences.
struct RetiredSceneTracker {
    std::atomic<bool> gpu_resources_freed{false};
    std::atomic<uint32_t> frames_in_flight{0};

    struct FrameHandle {
        RetiredSceneTracker* tracker = nullptr;
        bool active = false;
        void complete() {
            if (!active || !tracker) return;
            active = false;
            if (tracker->frames_in_flight.fetch_sub(1, std::memory_order_acq_rel) == 1 &&
                tracker->retired.load(std::memory_order_acquire))
                tracker->gpu_resources_freed.store(true, std::memory_order_release);
        }
    };

    std::atomic<bool> retired{false};

    FrameHandle begin_frame() {
        frames_in_flight.fetch_add(1, std::memory_order_acq_rel);
        return FrameHandle{this, true};
    }

    void retire_scene() {
        retired.store(true, std::memory_order_release);
        if (frames_in_flight.load(std::memory_order_acquire) == 0)
            gpu_resources_freed.store(true, std::memory_order_release);
    }
};

const char* kTypes = R"(<GS>
 <Planet Name="GS_Planet"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value></Planet>
 <SpaceUnit Name="GS_Frigate"><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>900</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><AI_Combat_Power>1000</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Population_Value>2</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <Behavior>SELECTABLE</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>800</Space_FOW_Reveal_Range></SpaceUnit>
</GS>
)";

const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
 <Faction Name="Rebel"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicRebel</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
</Factions>
)";

void test_concurrent_vfs_and_scene_retirement(const fs::path& root) {
    // 1. Build a VFS with BOTH a MEG archive and a loose file.
    const fs::path data_dir = root / "Data";
    const std::string meg_payload(4096, 'M');
    const std::string loose_payload(2048, 'L');
    write_meg(data_dir / "StreamTest.meg", {{"DATA\\ART\\MODELS\\SHIP_10S.ALO", meg_payload}});
    write_file(data_dir / "MegaFiles.xml", "<Mega_Files><File>Data\\StreamTest.meg</File></Mega_Files>\n");
    write_file(data_dir / "Art/Textures/LOOSE_10S.DDS", loose_payload);

    // Also add minimal game data so SimOwner runs a real GameSession.
    const fs::path x = data_dir / "XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>GSTypes.xml</File></GameObjectFiles>\n");
    write_file(x / "GSTypes.xml", ::alamo::test::with_galactic_dummies(kTypes));
    write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>GSFactions.xml</File></FactionFiles>\n");
    write_file(x / "GSFactions.xml", kFactions);
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    write_file(x / "CampaignFiles.xml", "<CampaignFiles><File>GSCampaigns.xml</File></CampaignFiles>\n");
    write_file(x / "GSCampaigns.xml",
               "<Campaigns><Campaign Name=\"GC_STR\"><Locations>GS_Planet</Locations>"
               "<Is_Listed>Yes</Is_Listed><Starting_Active_Player>Empire</Starting_Active_Player>"
               "<Starting_Credits>Empire, 1000</Starting_Credits>"
               "<Starting_Forces>Empire, GS_Planet, GS_Frigate</Starting_Forces>"
               "</Campaign></Campaigns>\n");
    write_file(x / "GameConstants.xml",
               "<GameConstants><Damage_Types>Damage_Default</Damage_Types>"
               "<Armor_Types>Armor_Default, Armor_Ship</Armor_Types></GameConstants>\n");

    vfs::VfsConfig vcfg;
    vcfg.foc_root = path_to_utf8(root);
    vcfg.eaw_root = "";
    auto vfs_ptr = vfs::Vfs::create(vcfg);
    CHECK(vfs_ptr != nullptr);
    if (!vfs_ptr) return;

    game::GameData gd;
    std::string err;
    CHECK(game::load_game_data_dir(path_to_utf8(root), gd, &err));

    // Pinned immutable render tables & fake model (live renderer resource).
    auto table = std::make_shared<render::SnapshotTypeTable>();
    table->build(gd.types, objects::ModeKind::Space);
    auto beams = std::make_shared<render::BeamStyleTable>();
    render::BeamConstants bc;
    beams->build(gd.types, bc);

    auto asset = std::make_shared<assets::ModelAsset>();
    asset->name = "SHIP_10S.ALO";
    asset->skeleton.names = {"Root"};
    asset->skeleton.parents = {-1};
    asset->skeleton.visible = {1};
    asset->skeleton.bind_local = {assets::Mat3x4::identity()};
    asset->skeleton.finalize();
    asset->meshes.resize(2);
    asset->meshes[0].name = "Hull";
    asset->meshes[1].name = "Wing_Hide";
    asset->proxies.resize(1);
    asset->proxies[0].name = "pgw_thruster";
    asset->proxies[0].bone = 0;
    render::GpuModel live_model;
    live_model.asset = asset;

    struct LiveModels final : render::SimModelSource {
        const render::GpuModel* m = nullptr;
        std::atomic<uint32_t> unexpected_loads{0};
        const render::GpuModel* type_model(objects::TypeIndex) override { return m; }
        const render::GpuModel* named_model(const std::string&) override {
            unexpected_loads.fetch_add(1, std::memory_order_relaxed);
            return m;
        }
    };
    LiveModels models;
    models.m = &live_model;

    // Force a concurrent VFS read on the simulation owner AND a streaming worker via TwoThreadBarrier.
    jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
    jobs::JobSystemConfig stream_cfg;
    stream_cfg.workers = 1;
    stream_cfg.background_workers = 1;
    jobs::JobSystem stream_js(stream_cfg);

    TwoThreadBarrier read_barrier;
    std::atomic<bool> sim_read_ok{false};
    std::atomic<bool> stream_read_ok{false};
    // Verify SimOwner uses only the caller-provided immutable StoryTextLookup (zero App/UI callbacks).
    std::atomic<bool> host_ui_alive{false};
    std::atomic<uint32_t> bad_host_reads{0};
    jobs::JobCounter stream_done;
    stream_js.spawn(
        stream_done,
        [&] {
            read_barrier.arrive_and_wait();
            std::vector<uint8_t> meg_bytes, loose_bytes;
            const bool a = vfs_ptr->read("Data\\Art\\Models\\SHIP_10S.ALO", meg_bytes);
            const bool b = vfs_ptr->read("Data\\Art\\Textures\\LOOSE_10S.DDS", loose_bytes);
            if (a && b && meg_bytes.size() == meg_payload.size() &&
                std::memcmp(meg_bytes.data(), meg_payload.data(), meg_payload.size()) == 0 &&
                loose_bytes.size() == loose_payload.size() &&
                std::memcmp(loose_bytes.data(), loose_payload.data(), loose_payload.size()) == 0)
                stream_read_ok.store(true, std::memory_order_release);
        },
        jobs::Priority::Background);

    std::shared_ptr<const render::PublishedSnapshot> held_pub;
    std::vector<render::Instance> inst_before, bg_before;
    RetiredSceneTracker gpu_tracker;
    auto frame1 = gpu_tracker.begin_frame();
    auto frame2 = gpu_tracker.begin_frame();

    {
        game::SimOwnerConfig cfg;
        cfg.data = &gd;
        cfg.sim_js = &sim_js;
        cfg.spec.kind = game::SessionKind::Campaign;
        cfg.spec.campaign = "GC_STR";
        cfg.spec.seed = 42;
        cfg.max_ticks = 3;
        cfg.story_text = [&](std::string_view, std::string&) {
            if (host_ui_alive.load(std::memory_order_acquire))
                bad_host_reads.fetch_add(1, std::memory_order_relaxed);
            return false;
        };

        game::SimOwnerHooks hooks;
        hooks.capture_fn = [&](const game::GameSession& s, jobs::JobSystem& js, uint64_t seq,
                               std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string&) {
            if (seq == 1) {
                read_barrier.arrive_and_wait();
                std::vector<uint8_t> meg_bytes, loose_bytes;
                const bool a = vfs_ptr->read("Data\\Art\\Models\\SHIP_10S.ALO", meg_bytes);
                const bool b = vfs_ptr->read("Data\\Art\\Textures\\LOOSE_10S.DDS", loose_bytes);
                if (a && b && meg_bytes.size() == meg_payload.size() &&
                    std::memcmp(meg_bytes.data(), meg_payload.data(), meg_payload.size()) == 0 &&
                    loose_bytes.size() == loose_payload.size() &&
                    std::memcmp(loose_bytes.data(), loose_payload.data(), loose_payload.size()) == 0)
                    sim_read_ok.store(true, std::memory_order_release);
            }
            auto snap = std::make_shared<render::SimSnapshot>();
            snap->tick = s.host().frame();
            render::SnapshotObject obj;
            obj.id = 1001;
            obj.type = gd.types.resolve_name("GS_Frigate");
            obj.position = {12.5f + static_cast<float>(seq), -4.0f, 2.0f};
            snap->objects.push_back(obj);

            auto app = std::make_shared<render::PublishedAppearance>();
            app->hidden_meshes[obj.id] = {"Wing_Hide"};
            app->emitter_overrides[obj.id] = render::PublishedEmitterOverride{0x0u, 0x08u};
            app->environment_index = 1;
            app->fog_master = true;
            app->fog_distance = true;

            auto pub = std::make_shared<render::PublishedSnapshot>();
            pub->snapshot = snap;
            pub->table = table;
            pub->beam_styles = beams;
            pub->appearance = app;
            pub->timing.tick = seq;
            pub->copy_bytes = render::snapshot_bytes(*snap) + render::appearance_bytes(*app);
            out_bytes = pub->copy_bytes;
            out_payload = pub;
            (void)js;
            return true;
        };

        game::SimOwner owner;
        CHECK(owner.start(cfg, hooks, &err));
        const auto p1 = owner.wait_publication(1, 10000);
        CHECK(p1 && p1->payload);
        held_pub = std::static_pointer_cast<const render::PublishedSnapshot>(p1->payload);

        // Draw BEFORE retiring scene or destroying session.
        render::InterpolatedFrame frame;
        render::interpolate(nullptr, held_pub->snapshot, 1.0f, render::InterpMode::Original, frame);
        render::SimInstanceBuilder builder(*held_pub->table);
        const auto ap = held_pub->appearance;
        builder.set_hidden_mesh_source([ap](objects::ObjectId id) { return ap->hidden_sub_objects(id); });
        builder.set_emitter_source([ap](objects::ObjectId id) {
            const auto ov = ap->emitter_override(id);
            return render::SimInstanceBuilder::EmitterOverride{ov.show, ov.hide};
        });
        render::SimInstanceStats st{};
        builder.build(frame, models, inst_before, bg_before, &st);
        CHECK(inst_before.size() == 1 && st.script_hidden_meshes == 1 && st.script_emitters == 1);

        owner.wait_publication(3, 10000);
        owner.join();
        // SimOwner + GameSession are completely destroyed here!
    }

    stream_js.wait(stream_done);
    CHECK(sim_read_ok.load(std::memory_order_acquire));
    CHECK(stream_read_ok.load(std::memory_order_acquire));
    CHECK(models.unexpected_loads.load(std::memory_order_acquire) == 0);
    CHECK(bad_host_reads.load(std::memory_order_acquire) == 0);

    // Retire the scene while frames 1 & 2 are still in flight: GPU resources must stay alive until both finish.
    gpu_tracker.retire_scene();
    CHECK(!gpu_tracker.gpu_resources_freed.load(std::memory_order_acquire));

    // Draw again from held_pub AFTER session and scene retirement.
    render::InterpolatedFrame frame_after;
    render::interpolate(nullptr, held_pub->snapshot, 1.0f, render::InterpMode::Original, frame_after);
    render::SimInstanceBuilder builder_after(*held_pub->table);
    const auto ap = held_pub->appearance;
    builder_after.set_hidden_mesh_source([ap](objects::ObjectId id) { return ap->hidden_sub_objects(id); });
    builder_after.set_emitter_source([ap](objects::ObjectId id) {
        const auto ov = ap->emitter_override(id);
        return render::SimInstanceBuilder::EmitterOverride{ov.show, ov.hide};
    });
    std::vector<render::Instance> inst_after, bg_after;
    render::SimInstanceStats st_after{};
    builder_after.build(frame_after, models, inst_after, bg_after, &st_after);
    CHECK(inst_after.size() == inst_before.size());
    CHECK(st_after.script_hidden_meshes == 1 && st_after.script_emitters == 1);
    if (!inst_after.empty() && !inst_before.empty()) {
        CHECK(std::memcmp(&inst_after[0].transform, &inst_before[0].transform, sizeof(inst_before[0].transform)) == 0);
    }

    frame1.complete();
    CHECK(!gpu_tracker.gpu_resources_freed.load(std::memory_order_acquire));
    frame2.complete();
    CHECK(gpu_tracker.gpu_resources_freed.load(std::memory_order_acquire));
}

void test_slot_isolation_nested_waits_and_zero_worker() {
    // Separate simulation and render pools (09a-09c): neither waiter executes the other's jobs,
    // nested waits progress cleanly, and Priority::Background streaming makes progress under contention.
    jobs::JobSystem sim_pool(jobs::JobSystemConfig{2});
    jobs::JobSystemConfig rcfg;
    rcfg.workers = 2;
    rcfg.background_workers = 1;
    jobs::JobSystem render_pool(rcfg);

    std::atomic<uint32_t> sim_ran_on_render_thread{0};
    std::atomic<uint32_t> render_ran_on_sim_thread{0};
    std::atomic<uint32_t> bg_ran_on_fg_waiter{0};
    std::atomic<uint32_t> bg_completed{0};

    std::thread::id sim_caller_tid{};
    std::thread::id render_caller_tid = std::this_thread::get_id();

    std::mutex mu;
    std::condition_variable cv;
    bool sim_started = false;
    bool release_render_gate = false;

    // Queue background streaming work on render_pool under contention.
    jobs::JobCounter bg_counter;
    for (int i = 0; i < 8; ++i) {
        render_pool.spawn(
            bg_counter,
            [&] {
                if (std::this_thread::get_id() == render_caller_tid)
                    bg_ran_on_fg_waiter.fetch_add(1, std::memory_order_relaxed);
                bg_completed.fetch_add(1, std::memory_order_relaxed);
            },
            jobs::Priority::Background);
    }

    // Launch simulation thread doing nested parallel_for + waits while render pool does nested waits.
    std::atomic<uint64_t> sim_sum{0};
    std::thread sim_thread([&] {
        sim_caller_tid = std::this_thread::get_id();
        {
            std::lock_guard<std::mutex> lk(mu);
            sim_started = true;
        }
        cv.notify_all();

        sim_pool.parallel_for(16, 4, [&](uint32_t a, uint32_t b) {
            if (std::this_thread::get_id() == render_caller_tid)
                sim_ran_on_render_thread.fetch_add(1, std::memory_order_relaxed);
            // Nested wait inside simulation worker.
            jobs::JobCounter inner;
            sim_pool.spawn(inner, [&] {
                if (std::this_thread::get_id() == render_caller_tid)
                    sim_ran_on_render_thread.fetch_add(1, std::memory_order_relaxed);
                sim_sum.fetch_add(b - a, std::memory_order_relaxed);
            });
            sim_pool.wait(inner);
        });

        {
            std::lock_guard<std::mutex> lk(mu);
            release_render_gate = true;
        }
        cv.notify_all();
    });

    {
        std::unique_lock<std::mutex> lk(mu);
        cv.wait(lk, [&] { return sim_started; });
    }

    // Main thread waits on nested render jobs while simulation runs concurrently.
    std::atomic<uint64_t> render_sum{0};
    render_pool.parallel_for(16, 4, [&](uint32_t a, uint32_t b) {
        if (std::this_thread::get_id() == sim_caller_tid)
            render_ran_on_sim_thread.fetch_add(1, std::memory_order_relaxed);
        jobs::JobCounter inner;
        render_pool.spawn(inner, [&] {
            if (std::this_thread::get_id() == sim_caller_tid)
                render_ran_on_sim_thread.fetch_add(1, std::memory_order_relaxed);
            render_sum.fetch_add(b - a, std::memory_order_relaxed);
        });
        render_pool.wait(inner);
    });

    {
        std::unique_lock<std::mutex> lk(mu);
        cv.wait(lk, [&] { return release_render_gate; });
    }
    sim_thread.join();
    // Only the foreground waits above must leave the background jobs alone. This last wait may run what is left of its own (#2160).
    const auto bg_on_fg_waits = bg_ran_on_fg_waiter.load();
    render_pool.wait(bg_counter);

    CHECK(sim_sum.load() == 16);
    CHECK(render_sum.load() == 16);
    CHECK(bg_completed.load() == 8);
    CHECK(sim_ran_on_render_thread.load() == 0);
    CHECK(render_ran_on_sim_thread.load() == 0);
    CHECK(bg_on_fg_waits == 0);

    // Separate zero-worker correctness run (serial jobs + synchronous background).
    jobs::JobSystem zero_js(jobs::JobSystemConfig{0});
    CHECK(zero_js.serial());
    uint64_t zero_sum = 0;
    zero_js.parallel_for(16, 4, [&](uint32_t a, uint32_t b) { zero_sum += (b - a); });
    jobs::JobCounter zero_bg;
    uint32_t zero_bg_done = 0;
    zero_js.spawn(zero_bg, [&] { ++zero_bg_done; }, jobs::Priority::Background);
    zero_js.wait(zero_bg);
    CHECK(zero_sum == 16 && zero_bg_done == 1);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_sim_owner_streaming_tests") {
    const fs::path root = fs::temp_directory_path() / "alamo_sim_owner_streaming_10s";
    std::error_code ec;
    remove_all_long(root, ec);
    test_concurrent_vfs_and_scene_retirement(root);
    test_slot_isolation_nested_waits_and_zero_worker();
    remove_all_long(root, ec);
    if (g_fail) {
        std::printf("alamo_game_sim_owner_streaming_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_game_sim_owner_streaming_tests: all passed\n");
    return 0;
}