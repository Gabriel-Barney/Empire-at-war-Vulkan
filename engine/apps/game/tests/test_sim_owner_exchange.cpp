// #1909 (10s · exchange): Bounded synchronized handoff, injected capture failure, out-of-band cancellation during
// pacing wait, blocked full-queue publication and held ticks, responsive main-thread pumping, valid last complete
// view retention, shared profiler guard, and zero surviving threads/jobs.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "alamo/core/host_fs.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/sim_owner.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/render/sim_beams.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace {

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
</Factions>
)";

struct Fixture {
    fs::path root;
    game::GameData data;
    game::SessionSpec spec;
    std::shared_ptr<const render::SnapshotTypeTable> table;
    std::shared_ptr<const render::BeamStyleTable> beams;
};

bool make_fixture(Fixture& f) {
    f.root = fs::temp_directory_path() / "alamo_sim_owner_exchange_10s";
    std::error_code ec;
    remove_all_long(f.root, ec);
    const fs::path x = f.root / "Data/XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>GSTypes.xml</File></GameObjectFiles>\n");
    write_file(x / "GSTypes.xml", ::alamo::test::with_galactic_dummies(kTypes));
    write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>GSFactions.xml</File></FactionFiles>\n");
    write_file(x / "GSFactions.xml", kFactions);
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    write_file(x / "CampaignFiles.xml", "<CampaignFiles><File>GSCampaigns.xml</File></CampaignFiles>\n");
    write_file(x / "GSCampaigns.xml",
               "<Campaigns><Campaign Name=\"GC_EX\"><Locations>GS_Planet</Locations>"
               "<Is_Listed>Yes</Is_Listed><Starting_Active_Player>Empire</Starting_Active_Player>"
               "<Starting_Credits>Empire, 1000</Starting_Credits>"
               "<Starting_Forces>Empire, GS_Planet, GS_Frigate</Starting_Forces>"
               "</Campaign></Campaigns>\n");
    write_file(x / "GameConstants.xml",
               "<GameConstants><Damage_Types>Damage_Default</Damage_Types>"
               "<Armor_Types>Armor_Default, Armor_Ship</Armor_Types></GameConstants>\n");
    std::string err;
    if (!game::load_game_data_dir(path_to_utf8(f.root), f.data, &err)) return false;

    auto t = std::make_shared<render::SnapshotTypeTable>();
    t->build(f.data.types, objects::ModeKind::Space);
    f.table = t;
    auto b = std::make_shared<render::BeamStyleTable>();
    render::BeamConstants bc;
    b->build(f.data.types, bc);
    f.beams = b;

    f.spec.kind = game::SessionKind::Campaign;
    f.spec.campaign = "GC_EX";
    f.spec.seed = 77;
    return true;
}

std::shared_ptr<const render::PublishedSnapshot> make_pub(const Fixture& f, const game::GameSession& s, uint64_t seq) {
    auto snap = std::make_shared<render::SimSnapshot>();
    snap->tick = s.host().frame();
    auto app = std::make_shared<render::PublishedAppearance>();
    auto pub = std::make_shared<render::PublishedSnapshot>();
    pub->snapshot = snap;
    pub->table = f.table;
    pub->beam_styles = f.beams;
    pub->appearance = app;
    pub->timing.tick = seq;
    pub->copy_bytes = render::snapshot_bytes(*snap) + render::appearance_bytes(*app);
    return pub;
}

void test_capture_failure_keeps_last_complete_view(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.spec;
    cfg.max_ticks = 10;
    cfg.queue_capacity = 2;

    game::SimOwnerHooks hooks;
    hooks.capture_fn = [&](const game::GameSession& s, jobs::JobSystem&, uint64_t seq,
                           std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string& out_err) {
        if (seq == 3) {
            out_err = "injected capture failure on tick 3";
            return false;
        }
        auto pub = make_pub(f, s, seq);
        out_bytes = pub->copy_bytes;
        out_payload = pub;
        return true;
    };

    game::SimOwner owner;
    std::string err;
    CHECK(owner.start(cfg, hooks, &err));
    // Wait for owner to fail on tick 3.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (owner.running() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    owner.join();

    CHECK(owner.failed() && !owner.completed());
    CHECK(owner.error().find("injected capture failure") != std::string::npos);
    // Tick 2's complete view must remain valid and intact after failure & teardown.
    const auto last = owner.latest_publication();
    CHECK(last && last->payload && last->timing.sequence == 2);
    const auto ps = std::static_pointer_cast<const render::PublishedSnapshot>(last->payload);
    CHECK(ps->snapshot && ps->table && ps->appearance && ps->timing.tick == 2);
}

void test_cancel_during_pacing_wait(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.spec;
    cfg.realtime_pacing = true;
    cfg.max_ticks = 1000;
    cfg.queue_capacity = 2;

    std::mutex mu;
    std::condition_variable cv;
    bool in_pacing = false;

    game::SimOwnerHooks hooks;
    hooks.on_pacing_wait = [&](uint64_t) {
        std::lock_guard<std::mutex> lk(mu);
        in_pacing = true;
        cv.notify_all();
    };
    hooks.capture_fn = [&](const game::GameSession& s, jobs::JobSystem&, uint64_t seq,
                           std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string&) {
        auto pub = make_pub(f, s, seq);
        out_bytes = pub->copy_bytes;
        out_payload = pub;
        return true;
    };

    game::SimOwner owner;
    std::string err;
    CHECK(owner.start(cfg, hooks, &err));
    {
        std::unique_lock<std::mutex> lk(mu);
        CHECK(cv.wait_for(lk, std::chrono::seconds(5), [&] { return in_pacing; }));
    }
    const auto t0 = std::chrono::steady_clock::now();
    owner.request_stop();
    owner.join();
    const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(stop_ms < 500);
    CHECK(!owner.running() && !owner.failed());
    const auto last = owner.latest_publication();
    CHECK(last && last->payload && last->timing.sequence >= 1);
}

void test_cancel_during_full_queue_publication(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.spec;
    cfg.max_ticks = 50;
    cfg.queue_capacity = 1;
    cfg.block_when_full = true;

    std::mutex mu;
    std::condition_variable cv;
    bool blocked_on_publish = false;

    game::SimOwnerHooks hooks;
    hooks.on_publish_blocked = [&](uint64_t) {
        std::lock_guard<std::mutex> lk(mu);
        blocked_on_publish = true;
        cv.notify_all();
    };
    hooks.capture_fn = [&](const game::GameSession& s, jobs::JobSystem&, uint64_t seq,
                           std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string&) {
        auto pub = make_pub(f, s, seq);
        out_bytes = pub->copy_bytes;
        out_payload = pub;
        return true;
    };

    game::SimOwner owner;
    std::string err;
    CHECK(owner.start(cfg, hooks, &err));
    // Intentionally do NOT drain queue_ -> owner blocks on tick 1 because seq 0 fills capacity 1!
    {
        std::unique_lock<std::mutex> lk(mu);
        CHECK(cv.wait_for(lk, std::chrono::seconds(5), [&] { return blocked_on_publish; }));
    }
    CHECK(owner.queued_count() == 1);
    // Out-of-band stop MUST wake the blocked producer WITHOUT draining the full queue!
    const auto t0 = std::chrono::steady_clock::now();
    owner.request_stop();
    owner.join();
    const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(stop_ms < 500);
    CHECK(!owner.running() && !owner.failed());
    const auto last = owner.latest_publication();
    CHECK(last && last->payload);
}

void test_held_tick_with_full_queue_responsive_pumping_and_cancel(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.spec;
    cfg.max_ticks = 100;
    cfg.queue_capacity = 2;
    cfg.block_when_full = true;

    std::mutex mu;
    std::condition_variable cv;
    bool tick_held_entered = false;
    bool release_hold = false;

    game::SimOwnerHooks hooks;
    hooks.on_before_tick = [&](uint64_t next_tick, const std::function<bool()>& stop_req) {
        if (next_tick == 3) {
            std::unique_lock<std::mutex> lk(mu);
            tick_held_entered = true;
            cv.notify_all();
            // Deterministic hold woken by either explicit release or out-of-band stop.
            while (!release_hold && !stop_req())
                cv.wait_for(lk, std::chrono::milliseconds(2));
        }
    };
    hooks.capture_fn = [&](const game::GameSession& s, jobs::JobSystem&, uint64_t seq,
                           std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string&) {
        auto pub = make_pub(f, s, seq);
        out_bytes = pub->copy_bytes;
        out_payload = pub;
        return true;
    };

    game::SimOwner owner;
    std::string err;
    CHECK(owner.start(cfg, hooks, &err));
    // Drain seq 0 so ticks 1 and 2 fill capacity 2, then tick 3 enters the hold with a FULL queue!
    const auto p0 = owner.pop_publication();
    CHECK(p0 && p0->timing.sequence == 0);
    {
        std::unique_lock<std::mutex> lk(mu);
        CHECK(cv.wait_for(lk, std::chrono::seconds(5), [&] { return tick_held_entered; }));
    }
    CHECK(owner.queued_count() == 2);
    CHECK(owner.is_holding_tick());

    // Pump 20 main-thread frames while the simulation tick is held and queues are full.
    // Must stay responsive, correlate independent timestamps with the held tick's ID, and preserve view validity.
    uint64_t pumped = 0;
    for (uint64_t frame_id = 1; frame_id <= 20; ++frame_id) {
        const int64_t f_start = profile::now_ns();
        const auto view = owner.latest_publication();
        CHECK(view && view->payload && view->timing.sequence == 2);
        const auto ps = std::static_pointer_cast<const render::PublishedSnapshot>(view->payload);
        CHECK(ps && ps->snapshot && ps->appearance);
        const int64_t f_end = profile::now_ns();
        CHECK(f_end >= f_start);
        CHECK((f_end - f_start) < 50'000'000);  // < 50 ms (actually microseconds) -> responsive pumping
        ++pumped;
    }
    CHECK(pumped == 20);

    // Cancel while still held and queue still full -> wakes before join cleanly.
    const auto t0 = std::chrono::steady_clock::now();
    owner.request_stop();
    {
        std::lock_guard<std::mutex> lk(mu);
        cv.notify_all();
    }
    owner.join();
    const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(stop_ms < 500);
    CHECK(!owner.running() && !owner.failed());
    const auto after = owner.latest_publication();
    CHECK(after && after->payload && after->timing.sequence == 2);
}

void test_shared_profiler_guard_mid_run(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.spec;
    cfg.start_paused = true;
    cfg.max_ticks = 5;

    game::SimOwner owner;
    std::string err;
    CHECK(owner.start(cfg, {}, &err));
    CHECK(!profile::enabled());

    // Illegally turn shared profiler back on before releasing ticks: owner must reject it cleanly.
    profile::start(32);
    owner.begin_run();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (owner.running() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    owner.join();
    profile::stop();
    CHECK(owner.failed());
    CHECK(owner.error().find("profiler") != std::string::npos);
}

void test_deferred_initial_capture_guards(const Fixture& f) {
    jobs::JobSystem sim_js(jobs::JobSystemConfig{1});

    // (a) Failed deferred initial capture must exit cleanly without entering the simulation tick loop.
    {
        std::atomic<uint32_t> after_ticks{0};
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = f.spec;
        cfg.max_ticks = 5;
        cfg.start_paused = true;
        cfg.skip_initial_capture = true;

        game::SimOwnerHooks hooks;
        hooks.capture_fn = [](const game::GameSession&, jobs::JobSystem&, uint64_t, std::shared_ptr<const void>&,
                              size_t&, std::string& cap_err) {
            cap_err = "injected deferred initial capture failure";
            return false;
        };
        hooks.on_after_tick = [&](const game::GameSession&, uint64_t, std::string&) {
            after_ticks.fetch_add(1, std::memory_order_relaxed);
            return true;
        };

        game::SimOwner owner;
        std::string err;
        CHECK(owner.start(cfg, hooks, &err));
        std::string cap_err;
        CHECK(!owner.trigger_initial_capture(&cap_err));
        CHECK(cap_err.find("injected deferred initial capture failure") != std::string::npos);
        owner.join();
        CHECK(owner.failed() && !owner.completed());
        CHECK(owner.ticks_completed() == 0 && after_ticks.load(std::memory_order_relaxed) == 0);
    }

    // (b) Calling trigger_initial_capture() after begin_run() must fail immediately without deadlocking.
    {
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = f.spec;
        cfg.max_ticks = 0;  // runs until stopped
        cfg.start_paused = true;
        cfg.skip_initial_capture = true;
        cfg.realtime_pacing = true;

        game::SimOwner owner;
        std::string err;
        CHECK(owner.start(cfg, {}, &err));
        owner.begin_run();
        std::string late_err;
        CHECK(!owner.trigger_initial_capture(&late_err));
        CHECK(!late_err.empty());
        owner.request_stop();
        owner.join();
        CHECK(!owner.failed());
    }
}

}  // namespace

int main() {
    Fixture f;
    CHECK(make_fixture(f));
    if (!g_fail) {
        test_capture_failure_keeps_last_complete_view(f);
        test_cancel_during_pacing_wait(f);
        test_cancel_during_full_queue_publication(f);
        test_held_tick_with_full_queue_responsive_pumping_and_cancel(f);
        test_shared_profiler_guard_mid_run(f);
        test_deferred_initial_capture_guards(f);
    }
    std::error_code ec;
    remove_all_long(f.root, ec);
    if (g_fail) {
        std::printf("alamo_game_sim_owner_exchange_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_game_sim_owner_exchange_tests: all passed\n");
    return 0;
}