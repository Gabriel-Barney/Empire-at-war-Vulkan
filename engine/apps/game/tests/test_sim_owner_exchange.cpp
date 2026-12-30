// #1909 (10s · exchange) / #1922 (10): Bounded synchronized handoff, CommandAdmissionQueue bounded requests &
// payload bytes, reserved reply space, gameplay feedback non-overtaking barrier, injected capture failure,
// minimized presentation, out-of-band cancellation during pacing/saturation/held-ticks, responsive main-thread
// pumping, valid last complete view retention, shared profiler guard, and zero surviving threads/jobs.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/game/campaign_poll.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/media_gate.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/sim_owner.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/render/sim_beams.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/runner.hpp"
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

// #1922: Bound BOTH requests AND payload bytes in CommandAdmissionQueue, reserve reply slot + bytes on acceptance,
// verify explicit refusals, high-water marks, and zero dropped replies under saturation.
void test_admission_bounded_requests_bytes_and_reply_retention(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{1});
    game::GameSession sess(f.data, js, f.spec);
    CHECK(sess.start());
    CHECK(sess.tick());

    const uint64_t gen = 11;
    const uint64_t mode = sess.active_mode_instance();
    CHECK(mode != 0);

    // Tiny budgets: 4 requests, 4 replies, 128 inbox payload bytes, 64 reply payload bytes.
    game::CommandAdmissionQueue q(/*inbox_capacity=*/4, /*reply_capacity=*/4, /*inbox_byte_capacity=*/128,
                                  /*reply_byte_capacity=*/64);
    CHECK(q.inbox_byte_capacity() == 128);
    CHECK(q.reply_byte_capacity() == 64);

    // Build a select command with 18 IDs (72+ bytes payload) -> 1 fits in 128B inbox, 2nd exceeds inbox byte cap!
    std::vector<commands::ObjectId> ids;
    for (uint32_t i = 1; i <= 18; ++i) ids.push_back(i);
    const auto a1 = q.enqueue_command(gen, mode, commands::ev::select(ids));
    CHECK(a1.accepted());
    CHECK(q.inbox_size() == 1 && q.reserved_replies() == 1);
    const size_t first_bytes = q.inbox_bytes();
    CHECK(first_bytes > 64 && first_bytes <= 128);

    const auto a2_over_bytes = q.enqueue_command(gen, mode, commands::ev::select(ids));
    CHECK(a2_over_bytes.refused());
    CHECK(a2_over_bytes.refusal == game::AdmissionRefusal::PayloadBudgetFull);
    CHECK(q.stats().refused_bytes == 1);
    CHECK(q.inbox_size() == 1 && q.reserved_replies() == 1);
    CHECK(q.inbox_bytes() == first_bytes);

    // Drain 1st request without taking replies yet (reply 1 is retained, 0 reply payload bytes).
    const auto d1 = q.drain_on_owner(sess, gen, mode);
    CHECK(d1.total_drained == 1 && d1.commands_scheduled == 1);
    CHECK(q.inbox_size() == 0 && q.inbox_bytes() == 0);
    CHECK(q.reply_size() == 1 && q.reserved_replies() == 0 && q.reply_bytes() == 0);

    // Test reserved reply byte budget: 40-byte rename fits in 64B reply budget; a 2nd 40-byte rename is refused!
    const std::string name40(40, 'A');
    const std::string name20(20, 'B');
    const auto r1 = q.enqueue_command(gen, mode, commands::ev::stop(), std::nullopt, {}, 101, name40);
    CHECK(r1.accepted());
    CHECK(q.reserved_reply_bytes() == 40);

    const auto r2_over_reply_bytes = q.enqueue_command(gen, mode, commands::ev::stop(), std::nullopt, {}, 102, name40);
    CHECK(r2_over_reply_bytes.refused());
    CHECK(r2_over_reply_bytes.refusal == game::AdmissionRefusal::PayloadBudgetFull);
    CHECK(q.stats().refused_bytes == 2);
    CHECK(q.reserved_reply_bytes() == 40);

    // Drain r1 so its 40 bytes move from reserved_reply_bytes into unread reply_bytes.
    const auto d2 = q.drain_on_owner(sess, gen, mode);
    CHECK(d2.total_drained == 1 && q.reply_size() == 2 && q.reply_bytes() == 40 && q.reserved_reply_bytes() == 0);

    // While 40B remain unread in replies_, another 40B rename is STILL refused, while a 20B rename fits (60 <= 64).
    const auto r3_still_over = q.enqueue_command(gen, mode, commands::ev::stop(), std::nullopt, {}, 103, name40);
    CHECK(r3_still_over.refused() && r3_still_over.refusal == game::AdmissionRefusal::PayloadBudgetFull);
    const auto r4_fits = q.enqueue_command(gen, mode, commands::ev::stop(), std::nullopt, {}, 104, name20);
    CHECK(r4_fits.accepted() && q.reserved_reply_bytes() == 20);

    // Saturate reply count (reply_size 2 + reserved 1 = 3 -> 1 slot left out of 4).
    const auto r5_last_slot = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(r5_last_slot.accepted());
    const auto r6_count_full = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(r6_count_full.refused() && r6_count_full.refusal == game::AdmissionRefusal::InboxFull);
    CHECK(q.stats().refused_full == 1);

    const auto d3 = q.drain_on_owner(sess, gen, mode);
    CHECK(d3.total_drained == 2 && q.reply_size() == 4 && q.reply_bytes() == 60);
    CHECK(q.reserved_replies() == 0 && q.reserved_reply_bytes() == 0);
    CHECK(q.stats().replies_dropped == 0);

    // Check high-water marks stayed within every configured bound.
    CHECK(q.peak_inbox_size() <= 4);
    CHECK(q.peak_reply_size() == 4);
    CHECK(q.peak_inbox_bytes() <= 128);
    CHECK(q.peak_reply_bytes() == 60);
    CHECK(q.peak_retained_bytes() <= 128 + 64);

    // Verify all 4 replies were retained intact in exact FIFO acceptance order.
    std::vector<game::AdmissionAck> replies;
    q.take_replies(replies);
    CHECK(replies.size() == 4);
    CHECK(replies[0].id == a1.id && replies[0].scheduled());
    CHECK(replies[1].id == r1.id && replies[1].rename_name == name40);
    CHECK(replies[2].id == r4_fits.id && replies[2].rename_name == name20);
    CHECK(replies[3].id == r5_last_slot.id && replies[3].scheduled());
    CHECK(q.reply_size() == 0 && q.reply_bytes() == 0 && q.retained_bytes() == 0);
}

// #2035: the dedicated frame order. Frame N's story_ui_step enqueues gameplay feedback (a STORY_GENERIC click, a
// SelectPlanet) and the owner answers it before frame N+1. Frame N+1 takes those replies (App::frame reconciles right
// before input) and then submits the player's order.
void test_admission_feedback_reconciled_before_next_frame_input(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{1});
    game::GameSession sess(f.data, js, f.spec);
    CHECK(sess.start());
    CHECK(sess.tick());
    const uint64_t gen = 7;
    const uint64_t mode = sess.active_mode_instance();
    game::CommandAdmissionQueue q;
    std::vector<game::AdmissionAck> replies;
    for (int frame = 0; frame < 3; ++frame) {
        // frame N: story_ui_step's feedback; the owner thread drains it between frames
        CHECK(q.enqueue_gameplay_feedback(gen, mode, commands::ev::select({101})).accepted());
        (void)q.drain_on_owner(sess, gen, mode);
        // frame N+1: reconcile, then input
        replies.clear();
        q.take_replies(replies);
        CHECK(replies.size() == 1 && replies[0].is_gameplay_feedback);
        const auto order = q.enqueue_command(gen, mode, commands::ev::stop());
        CHECK(order.accepted());
        (void)q.drain_on_owner(sess, gen, mode);
        replies.clear();
        q.take_replies(replies);
        CHECK(replies.size() == 1 && replies[0].id == order.id && replies[0].scheduled());
    }
    CHECK(q.stats().refused_feedback_pending == 0);
}

// #1922: newer player orders never overtake pending gameplay feedback (queued feedback goes first, a published feedback
// cursor refuses them) and out-of-band cancellation is independent of full queues.
void test_admission_gameplay_feedback_no_overtaking_and_cancel(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{1});
    game::GameSession sess(f.data, js, f.spec);
    CHECK(sess.start());
    CHECK(sess.tick());

    const uint64_t gen = 21;
    const uint64_t mode = sess.active_mode_instance();
    CHECK(mode != 0);

    game::CommandAdmissionQueue q(/*inbox_capacity=*/4, /*reply_capacity=*/4, /*inbox_byte_capacity=*/512,
                                  /*reply_byte_capacity=*/256);

    // (a) Newer player orders are admitted and scheduled behind gameplay feedback in the inbox (#2155).
    const auto fb = q.enqueue_gameplay_feedback(gen, mode, commands::ev::select({101}));
    CHECK(fb.accepted() && fb.is_gameplay_feedback);
    CHECK(q.has_pending_gameplay_feedback() && q.pending_gameplay_feedback_count() == 1);

    const auto newer = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(newer.accepted());
    const auto ctrl_ok = q.enqueue_control(gen, mode, {game::ControlOpKind::SetFastForward, true, game::SimHold::None});
    CHECK(ctrl_ok.accepted());

    const auto d1 = q.drain_on_owner(sess, gen, mode);
    CHECK(d1.total_drained == 3 && d1.commands_scheduled == 2 && d1.controls_serviced == 1);
    CHECK(q.has_pending_gameplay_feedback() && q.pending_gameplay_feedback_count() == 1);

    // The feedback is scheduled but its reply is unread: still nothing a newer order could overtake.
    const auto newest = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(newest.accepted());

    std::vector<game::AdmissionAck> replies;
    q.take_replies(replies);
    CHECK(replies.size() == 3);
    CHECK(replies[0].id == fb.id && replies[0].is_gameplay_feedback && replies[0].scheduled());
    CHECK(replies[1].id == newer.id && replies[1].scheduled() && replies[1].sequence > replies[0].sequence);
    CHECK(replies[2].id == ctrl_ok.id && replies[2].is_control && replies[2].scheduled());
    CHECK(!q.has_pending_gameplay_feedback() && q.pending_gameplay_feedback_count() == 0);

    (void)q.drain_on_owner(sess, gen, mode);
    replies.clear();
    q.take_replies(replies);
    CHECK(replies.size() == 1 && replies[0].id == newest.id && replies[0].scheduled());

    // (b) Explicit cursor-based gameplay feedback barrier (synced with published/acknowledged event cursors).
    q.note_published_feedback_cursor(5);
    CHECK(q.has_pending_gameplay_feedback() && q.pending_gameplay_feedback_count() == 5);
    const auto blocked_by_cursor = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(blocked_by_cursor.refused() && blocked_by_cursor.refusal == game::AdmissionRefusal::FeedbackPending);

    q.acknowledge_feedback_cursor(3);
    CHECK(q.has_pending_gameplay_feedback() && q.pending_gameplay_feedback_count() == 2);
    const auto still_blocked_by_cursor = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(still_blocked_by_cursor.refused() && still_blocked_by_cursor.refusal == game::AdmissionRefusal::FeedbackPending);

    q.acknowledge_feedback_cursor(5);
    CHECK(!q.has_pending_gameplay_feedback() && q.pending_gameplay_feedback_count() == 0);
    const auto after_cursor_ack = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(after_cursor_ack.accepted());
    (void)q.drain_on_owner(sess, gen, mode);
    replies.clear();
    q.take_replies(replies);
    CHECK(replies.size() == 1 && replies[0].scheduled());

    // (c) Out-of-band cancellation is completely independent of full inbox, full replies, and feedback barriers.
    q.reset();
    q.set_capacities(/*inbox_capacity=*/2, /*reply_capacity=*/3);
    const auto s1 = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(s1.accepted());
    (void)q.drain_on_owner(sess, gen, mode);  // 1 unread reply in replies_
    const auto s2 = q.enqueue_command(gen, mode, commands::ev::stop());
    const auto s3 = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(s2.accepted() && s3.accepted());
    // Both inbox (2/2) and reply capacity (1 unread + 2 reserved = 3/3) are now 100% saturated!
    const auto s4_full = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(s4_full.refused() && s4_full.refusal == game::AdmissionRefusal::InboxFull);
    q.note_published_feedback_cursor(9);

    // Out-of-band cancel succeeds immediately despite complete queue saturation.
    q.request_cancel();
    CHECK(q.cancel_requested());

    const auto after_cancel_cmd = q.enqueue_command(gen, mode, commands::ev::stop());
    CHECK(after_cancel_cmd.refused() && after_cancel_cmd.refusal == game::AdmissionRefusal::Cancelled);
    const auto after_cancel_ctrl =
        q.enqueue_control(gen, mode, {game::ControlOpKind::Pause, true, game::SimHold::None});
    CHECK(after_cancel_ctrl.refused() && after_cancel_ctrl.refusal == game::AdmissionRefusal::Cancelled);

    // Owner drain under cancellation refuses queued requests with Cancelled without dropping any replies.
    const auto d_cancel = q.drain_on_owner(sess, gen, mode);
    CHECK(d_cancel.total_drained == 2 && d_cancel.commands_scheduled == 0 && d_cancel.refused == 2);
    CHECK(q.reply_size() == 3 && q.reserved_replies() == 0 && q.stats().replies_dropped == 0);

    replies.clear();
    q.take_replies(replies);
    CHECK(replies.size() == 3);
    CHECK(replies[0].id == s1.id && replies[0].scheduled());
    CHECK(replies[1].id == s2.id && replies[1].refused() && replies[1].refusal == game::AdmissionRefusal::Cancelled);
    CHECK(replies[2].id == s3.id && replies[2].refused() && replies[2].refusal == game::AdmissionRefusal::Cancelled);
}

// #1922: End-to-end SimOwner + CommandAdmissionQueue under minimized presentation, simultaneous saturation of
// snapshot and command queues, and clean out-of-band cancellation with zero dropped replies or surviving threads.
void test_sim_owner_minimized_and_saturated_admission_cancel(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.spec;
    cfg.max_ticks = 200;
    cfg.queue_capacity = 2;
    cfg.block_when_full = true;

    game::CommandAdmissionQueue admission(/*inbox_capacity=*/2, /*reply_capacity=*/3, /*inbox_byte_capacity=*/256,
                                          /*reply_byte_capacity=*/128);
    constexpr uint64_t kGen = 42;

    std::mutex mu;
    std::condition_variable cv;
    bool blocked_on_publish = false;
    game::GameSession* owner_session = nullptr;
    std::atomic<uint64_t> active_mode{0};

    game::SimOwnerHooks hooks;
    hooks.on_session_ready = [&](game::GameSession& s, std::string&) {
        owner_session = &s;
        active_mode.store(s.active_mode_instance(), std::memory_order_release);
        return true;
    };
    hooks.on_after_tick = [&](const game::GameSession& s, uint64_t, std::string&) {
        if (owner_session == &s) {
            (void)admission.drain_on_owner(*owner_session, kGen, owner_session->active_mode_instance());
        }
        return true;
    };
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

    // Phase 1: Minimized presentation — retain initial view (drawn before minimize) while continuing to pop
    // publications and consume admission replies so tiny queue_capacity = 2 never stalls.
    const auto retained_before_minimize = owner.latest_publication();
    CHECK(retained_before_minimize && retained_before_minimize->payload);

    const uint64_t mode = active_mode.load(std::memory_order_acquire);
    CHECK(mode != 0);
    uint64_t popped_count = 0;
    uint64_t replies_seen = 0;
    const auto phase1_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((popped_count < 6 || replies_seen < 2) && std::chrono::steady_clock::now() < phase1_deadline) {
        if (admission.inbox_size() == 0 && admission.reply_size() == 0) {
            (void)admission.enqueue_command(kGen, mode, commands::ev::stop());
        }
        if (const auto p = owner.pop_publication()) {
            ++popped_count;
        }
        std::vector<game::AdmissionAck> reps;
        admission.take_replies(reps);
        replies_seen += reps.size();
        std::this_thread::yield();
    }
    CHECK(popped_count >= 6);
    CHECK(replies_seen >= 2);

    // Phase 2: Pause consumer draining -> SimOwner blocks on full queue_capacity = 2; also saturate admission queue!
    {
        std::lock_guard<std::mutex> lk(mu);
        blocked_on_publish = false;
    }
    (void)owner.pop_publication();
    {
        // A callback for the full queue before that pop may still be in flight.
        std::unique_lock<std::mutex> lk(mu);
        CHECK(cv.wait_for(lk, std::chrono::seconds(5), [&] { return blocked_on_publish && owner.queued_count() == 2; }));
    }
    CHECK(owner.queued_count() == 2);

    // Fill admission inbox to capacity while owner is blocked on full publication queue.
    size_t accepted_while_blocked = 0;
    bool saw_full_refusal = false;
    for (int i = 0; i < 6; ++i) {
        const auto a = admission.enqueue_command(kGen, mode, commands::ev::stop());
        if (a.accepted()) {
            ++accepted_while_blocked;
        } else if (a.refused() && a.refusal == game::AdmissionRefusal::InboxFull) {
            saw_full_refusal = true;
        }
    }
    CHECK(accepted_while_blocked > 0);
    CHECK(saw_full_refusal);

    // Phase 3: Out-of-band cancellation on both admission queue and SimOwner wakes immediately without draining!
    const auto t0 = std::chrono::steady_clock::now();
    admission.request_cancel();
    owner.request_stop();
    owner.join();
    const auto stop_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(stop_ms < 500);
    CHECK(!owner.running() && !owner.failed());
    CHECK(admission.cancel_requested());
    CHECK(admission.stats().replies_dropped == 0);

    // Both the pre-minimization retained view and the latest complete view remain valid after teardown.
    const auto ps_retained = std::static_pointer_cast<const render::PublishedSnapshot>(retained_before_minimize->payload);
    CHECK(ps_retained && ps_retained->snapshot && ps_retained->appearance);
    const auto latest = owner.latest_publication();
    CHECK(latest && latest->payload && latest->timing.sequence >= 6);
    const auto ps_latest = std::static_pointer_cast<const render::PublishedSnapshot>(latest->payload);
    CHECK(ps_latest && ps_latest->snapshot && ps_latest->appearance);
}

// #1927 (13b): Live SimOwner thread honours MediaGateFence, drains reserved feedback before the next tick even when
// the normal CommandAdmissionQueue is saturated, and wakes immediately on request_stop() while main is stalled.
void test_sim_owner_media_gate_fence_and_cancel_1927(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::MediaGateFence fence;
    constexpr uint64_t kGen = 7;
    constexpr uint64_t kMode = 1;

    const auto wait_for_cond = [](const auto& pred, int timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!pred()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return true;
    };

    // Open a pausing movie gate before tick 1.
    const game::MediaGateOpId op1 = fence.open_gate(game::MediaGateRequest::pausing_movie(kGen, kMode, 0, "Intro_Gate_Movie"));
    CHECK(op1 != game::kNoMediaGateOpId);

    // Saturate a normal player-order inbox to prove MediaGateFence does not depend on normal inbox capacity.
    game::CommandAdmissionQueue normal_inbox(2, 4);
    for (int i = 0; i < 2; ++i) {
        const game::AdmissionAck a = normal_inbox.enqueue_command(kGen, kMode, commands::ev::stop());
        CHECK(a.accepted());
    }
    CHECK(normal_inbox.enqueue_command(kGen, kMode, commands::ev::stop()).refusal == game::AdmissionRefusal::InboxFull);

    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.spec;
    cfg.max_ticks = 4;
    cfg.queue_capacity = 4;
    cfg.media_gate = &fence;
    cfg.session_generation = kGen;
    cfg.mode_instance = kMode;

    game::SimOwnerHooks hooks;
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
    if (!err.empty()) std::printf("  media_gate start err: %s\n", err.c_str());

    // Owner should block on op1 before tick 1 while holding_tick() is true.
    CHECK(wait_for_cond([&] { return owner.is_holding_tick(); }, 2000));
    CHECK(owner.ticks_completed() == 0);

    // Ack without required feedback must be rejected and keep owner held.
    CHECK(fence.acknowledge(op1, kGen, kMode) == game::MediaGateAckStatus::MissingRequiredFeedback);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(owner.ticks_completed() == 0);

    // Supply reserved STORY_MOVIE_DONE and ack while normal_inbox is still 100% saturated!
    CHECK(fence.supply_feedback_and_ack(op1, kGen, kMode, game::make_movie_done_feedback("Intro_Gate_Movie")) ==
          game::MediaGateAckStatus::Acknowledged);

    // Owner now unblocks, drains reserved feedback, and completes all 4 ticks cleanly.
    CHECK(wait_for_cond([&] { return owner.completed(); }, 3000));
    owner.join();
    CHECK(!owner.failed());
    CHECK(owner.ticks_completed() == 4);
    CHECK(fence.stats().feedback_reserved_delivered == 1);

    // Second run: open a blocking speech gate, stall main, and verify request_stop() wakes owner immediately.
    fence.reset();
    const game::MediaGateOpId op2 = fence.open_gate(game::MediaGateRequest::blocking_speech(kGen, kMode, 0, "Stalled_Speech"));
    CHECK(op2 != game::kNoMediaGateOpId);
    game::SimOwner owner2;
    CHECK(owner2.start(cfg, hooks, &err));
    CHECK(wait_for_cond([&] { return owner2.is_holding_tick(); }, 2000));
    const auto t0 = std::chrono::steady_clock::now();
    owner2.request_stop();
    owner2.join();
    const auto stop_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(stop_ms < 500);
    CHECK(!owner2.failed() && owner2.ticks_completed() == 0);
}

bool make_two_faction_skirmish_data(const char* dir_name, fs::path& out_root, game::GameData& out_data,
                                    std::shared_ptr<terrain::MapData>& out_map) {
    out_root = fs::temp_directory_path() / dir_name;
    std::error_code ec;
    remove_all_long(out_root, ec);
    const fs::path x = out_root / "Data/XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>GSTypes.xml</File></GameObjectFiles>\n");
    write_file(x / "GSTypes.xml", ::alamo::test::with_galactic_dummies(kTypes));
    write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>GSFactions.xml</File></FactionFiles>\n");
    write_file(x / "GSFactions.xml",
               "<Factions>"
               "<Faction Name=\"Empire\"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI>"
               "<Can_Control_Planets>Yes</Can_Control_Planets><Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap>"
               "<Space_Retreat_Countdown_Seconds>1</Space_Retreat_Countdown_Seconds></Faction>"
               "<Faction Name=\"Rebel\"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicRebel</Basic_AI>"
               "<Can_Control_Planets>Yes</Can_Control_Planets><Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap>"
               "<Space_Retreat_Countdown_Seconds>1</Space_Retreat_Countdown_Seconds></Faction>"
               "<Faction Name=\"Neutral\"><Is_Neutral>Yes</Is_Neutral></Faction>"
               "</Factions>\n");
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    write_file(x / "CampaignFiles.xml", "<CampaignFiles></CampaignFiles>\n");
    write_file(x / "GameConstants.xml",
               "<GameConstants><Damage_Types>Damage_Default</Damage_Types>"
               "<Armor_Types>Armor_Default, Armor_Ship</Armor_Types></GameConstants>\n");
    std::string err;
    if (!game::load_game_data_dir(path_to_utf8(out_root), out_data, &err)) return false;

    out_map = std::make_shared<terrain::MapData>();
    out_map->space.present = true;
    out_map->playable.present = out_map->playable.has_outer_box = true;
    for (int i = 0; i < 3; ++i) {
        out_map->space.playable_min[i] = out_map->playable.outer_min[i] = -3000.0f;
        out_map->space.playable_max[i] = out_map->playable.outer_max[i] = 3000.0f;
    }
    return true;
}

game::SessionSpec make_two_faction_skirmish_spec(const std::shared_ptr<terrain::MapData>& map, bool hop,
                                                 uint32_t battle_max_frames) {
    game::SessionSpec s;
    s.kind = game::SessionKind::Skirmish;
    s.skirmish_map = "GS_SPACE";
    s.skirmish_map_data = map;
    s.skirmish_hop = hop;
    s.battle_max_frames = battle_max_frames;
    s.skirmish.land = false;
    s.skirmish.human_faction = "Empire";
    s.skirmish.ai_faction = "Rebel";
    s.skirmish.units_human = {"GS_Frigate"};
    s.skirmish.units_ai = {"GS_Frigate"};
    s.skirmish.planet_type = "GS_Planet";
    s.seed = 77;
    return s;
}

// #1937 (19a.1): Monotonic GameSession::active_mode_instance() (never 0, strictly increasing across transitions).
void test_monotonic_active_mode_instance_1937(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{1});

    // Campaign galaxy starts at mode_instance 2 (fought=0, in_battle=false -> (0+1)*2 - 0 = 2).
    game::GameSession camp(f.data, js, f.spec);
    CHECK(camp.active_mode_instance() == 0);  // before start()
    CHECK(camp.start());
    CHECK(!camp.in_battle());
    CHECK(camp.active_mode_instance() == 2);
    CHECK(camp.tick());
    CHECK(camp.active_mode_instance() == 2);

    fs::path sk_root;
    game::GameData sk_data;
    std::shared_ptr<terrain::MapData> map;
    CHECK(make_two_faction_skirmish_data("alamo_sim_owner_exchange_mode_mono", sk_root, sk_data, map));

    // (a) Direct skirmish (skirmish_hop=false): enters battle and exits monotonically.
    {
        game::GameSession dsk(sk_data, js, make_two_faction_skirmish_spec(map, /*hop=*/false, /*battle_max_frames=*/20));
        CHECK(dsk.start());
        const uint64_t m_start = dsk.active_mode_instance();
        CHECK(m_start > 0);
        for (int i = 0; i < 10 && !dsk.in_battle(); ++i) CHECK(dsk.tick());
        CHECK(dsk.in_battle());
        const uint64_t m_direct = dsk.active_mode_instance();
        CHECK((m_direct == 1 || m_direct == 3) && m_direct >= m_start);
        for (int i = 0; i < 60 && dsk.in_battle(); ++i) CHECK(dsk.tick());
        CHECK(!dsk.in_battle());
        CHECK(dsk.active_mode_instance() == m_direct + 1u);
    }

    // (b) Hop skirmish (galaxy -> battle -> galaxy): strictly monotonic 2 -> 3 -> 4 (never regresses!).
    game::GameSession sk(sk_data, js, make_two_faction_skirmish_spec(map, /*hop=*/true, /*battle_max_frames=*/20));
    CHECK(sk.start());
    const uint64_t m_gal0 = sk.active_mode_instance();
    CHECK(m_gal0 == 2);
    uint64_t prev = m_gal0;
    for (int i = 0; i < 600 && !sk.in_battle(); ++i) {
        CHECK(sk.tick());
        const uint64_t cur = sk.active_mode_instance();
        CHECK(cur >= prev);
        prev = cur;
    }
    CHECK(sk.in_battle());
    const uint64_t m_battle1 = sk.active_mode_instance();
    CHECK(m_battle1 == 3 && m_battle1 > m_gal0);
    // Let battle 1 end via battle_max_frames -> returning to galaxy MUST advance monotonically (3 -> 4, NOT regress to 2!).
    for (int i = 0; i < 120 && sk.in_battle(); ++i) {
        CHECK(sk.tick());
        const uint64_t cur = sk.active_mode_instance();
        CHECK(cur >= m_battle1);
    }
    CHECK(!sk.in_battle());
    const uint64_t m_gal1 = sk.active_mode_instance();
    CHECK(m_gal1 == 4 && m_gal1 > m_battle1);
    std::error_code ec;
    remove_all_long(sk_root, ec);
}

// #1937 (19a.1): SimOwner with CampaignPollChannel active:
//   * Zero ticks run when zero frame polls arrive (no free 30 Hz WaitableTimer ticking in galaxy).
//   * enqueue_session_op, CommandAdmissionQueue controls, park()/resume_parked(), and stop/join complete < 100 ms
//     with ZERO frame polls arriving.
//   * Eligible Begin/AfterPresent polls advance exactly 1 tick per due poll and reject stale epochs.
void test_sim_owner_campaign_poll_zero_frame_responsiveness_1937(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::CampaignPollChannel poll_ch;
    game::CommandAdmissionQueue admission;
    constexpr uint64_t kGen = 9;

    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.spec;
    cfg.realtime_pacing = true;
    cfg.max_ticks = 0;
    cfg.queue_capacity = 4;
    cfg.session_generation = kGen;
    cfg.mode_instance = 0;  // dynamic mode_instance
    cfg.campaign_poll = &poll_ch;

    game::SimOwnerHooks hooks;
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
    CHECK(poll_ch.active_generation() == kGen);
    CHECK(poll_ch.active_mode_instance() == 2);

    // 1. With ZERO frame polls arriving, owner MUST NOT tick freely on the 30 Hz timer.
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CHECK(owner.ticks_completed() == 0);

    // 2. enqueue_session_op executes promptly (< 100 ms) with ZERO frame polls arriving.
    {
        std::mutex op_mu;
        std::condition_variable op_cv;
        bool op_done = false;
        uint64_t seen_mode = 0;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(owner.enqueue_session_op([&](game::GameSession& s) {
            seen_mode = s.active_mode_instance();
            std::lock_guard<std::mutex> lk(op_mu);
            op_done = true;
            op_cv.notify_all();
        }));
        {
            std::unique_lock<std::mutex> lk(op_mu);
            CHECK(op_cv.wait_for(lk, std::chrono::milliseconds(500), [&] { return op_done; }));
        }
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(elapsed_ms < 100);
        CHECK(seen_mode == 2);
    }

    // 3. CommandAdmissionQueue control op (Pause/Resume) services promptly (< 100 ms) with ZERO frame polls.
    {
        const auto ctrl = admission.enqueue_control(kGen, 2, {game::ControlOpKind::Pause, true, game::SimHold::None});
        CHECK(ctrl.accepted());
        std::mutex op_mu;
        std::condition_variable op_cv;
        bool drained = false;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(owner.enqueue_session_op([&](game::GameSession& s) {
            const auto d = admission.drain_on_owner(s, kGen, s.active_mode_instance());
            CHECK(d.controls_serviced == 1);
            std::lock_guard<std::mutex> lk(op_mu);
            drained = true;
            op_cv.notify_all();
        }));
        {
            std::unique_lock<std::mutex> lk(op_mu);
            CHECK(op_cv.wait_for(lk, std::chrono::milliseconds(500), [&] { return drained; }));
        }
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(elapsed_ms < 100);

        // Resume before sending polls below.
        const auto res_ctrl =
            admission.enqueue_control(kGen, 2, {game::ControlOpKind::Resume, false, game::SimHold::None});
        CHECK(res_ctrl.accepted());
        drained = false;
        CHECK(owner.enqueue_session_op([&](game::GameSession& s) {
            (void)admission.drain_on_owner(s, kGen, s.active_mode_instance());
            s.set_paused(false);
            std::lock_guard<std::mutex> lk(op_mu);
            drained = true;
            op_cv.notify_all();
        }));
        {
            std::unique_lock<std::mutex> lk(op_mu);
            CHECK(op_cv.wait_for(lk, std::chrono::milliseconds(500), [&] { return drained; }));
        }
    }

    // 4. park() / resume_parked() completes promptly (< 100 ms) with ZERO frame polls arriving.
    {
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(owner.park(500));
        const auto park_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(park_ms < 100 && owner.is_parked());
        owner.resume_parked();
    }

    // 5. Posting eligible Begin/AfterPresent pairs drives ticks cleanly (1 tick per due 33 ms poll).
    CHECK(!poll_ch.post_begin(kGen - 1, 2, 1, 100));  // stale gen rejected
    CHECK(!poll_ch.post_begin(kGen, 1, 1, 100));      // stale mode rejected

    CHECK(poll_ch.post_begin(kGen, 2, 1, 100));
    CHECK(poll_ch.post_after_present(kGen, 2, 1, 102));
    const auto p1 = owner.wait_publication(1, 500);
    CHECK(p1 && p1->timing.sequence >= 1 && owner.ticks_completed() == 1);

    // Sub-period poll (116 ms - 100 ms = 16 ms < 33 ms): polled by channel, FrameSynchronizer skips cleanly (no error).
    CHECK(poll_ch.post_begin(kGen, 2, 2, 116));
    CHECK(poll_ch.post_after_present(kGen, 2, 2, 118));
    // Next due poll (134 ms - 100 ms = 34 ms >= 33 ms): advances tick 2!
    CHECK(poll_ch.post_begin(kGen, 2, 3, 134));
    CHECK(poll_ch.post_after_present(kGen, 2, 3, 136));
    const auto p2 = owner.wait_publication(2, 500);
    CHECK(p2 && p2->timing.sequence >= 2 && owner.ticks_completed() == 2);

    // 6. Stop/join completes promptly (< 100 ms) with ZERO further polls arriving.
    const auto t_stop = std::chrono::steady_clock::now();
    owner.request_stop();
    owner.join();
    const auto stop_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t_stop).count();
    CHECK(stop_ms < 100);
    CHECK(!owner.running() && !owner.failed());
    CHECK(owner.ticks_completed() == 2);
}

// #1937 (19a.1): SimOwner with CampaignPollChannel transitions galaxy (2) -> battle (3) -> galaxy (4):
//   * In battle, tactical pacing ticks independently without campaign polls.
//   * Transitions update CampaignPollChannel active epoch, retire MediaGateFence, and mark pub->discontinuity.
void test_sim_owner_galaxy_battle_mode_transition_1937(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    fs::path sk_root;
    game::GameData sk_data;
    std::shared_ptr<terrain::MapData> map;
    CHECK(make_two_faction_skirmish_data("alamo_sim_owner_exchange_mode_trans", sk_root, sk_data, map));

    game::CampaignPollChannel poll_ch;
    game::MediaGateFence fence;
    constexpr uint64_t kGen = 14;

    game::SimOwnerConfig cfg;
    cfg.data = &sk_data;
    cfg.sim_js = &js;
    cfg.spec = make_two_faction_skirmish_spec(map, /*hop=*/false, /*battle_max_frames=*/8);
    cfg.realtime_pacing = false;  // immediate ticks once in tactical battle
    cfg.max_ticks = 0;
    cfg.queue_capacity = 16;
    cfg.session_generation = kGen;
    cfg.mode_instance = 0;
    cfg.campaign_poll = &poll_ch;
    cfg.media_gate = &fence;

    game::SimOwnerHooks hooks;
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
    const uint32_t m_start = poll_ch.active_mode_instance();
    CHECK(m_start == 2);

    // Send a single campaign poll to kick off the skirmish battle (galaxy 2 -> battle 3).
    // Once in battle, SimOwner MUST tick through all 8 tactical battle frames WITHOUT any further campaign polls,
    // then transition back to galaxy (mode_instance 4) with discontinuity flagged and return to waiting!
    CHECK(poll_ch.post_begin(kGen, m_start, 1, 100));
    CHECK(poll_ch.post_after_present(kGen, m_start, 1, 102));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (poll_ch.active_mode_instance() < 4 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(poll_ch.active_mode_instance() == 4);

    // Drain publications and verify discontinuity was flagged on mode transitions.
    uint32_t discontinuities = 0;
    while (const auto p = owner.pop_publication()) {
        if (p->timing.sequence > 0 && p->discontinuity) ++discontinuities;
    }
    CHECK(discontinuities >= 2);

    // Back in galaxy (mode 4): zero further ticks should occur without new campaign polls!
    const uint64_t ticks_after_return = owner.ticks_completed();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK(owner.ticks_completed() == ticks_after_return);

    owner.request_stop();
    owner.join();
    CHECK(!owner.failed());
    std::error_code ec;
    remove_all_long(sk_root, ec);
}
// #2071: with a queue of 1 that drops the oldest, the galaxy -> battle -> galaxy transitions' discontinuities are
// overwritten by later publications unless carried; the consumer must still see one.
void test_dropped_discontinuity_carries_2071() {
    game::SimOwnerPublication next, dropped;
    dropped.discontinuity = true;
    game::carry_dropped_publication(next, dropped);
    CHECK(next.discontinuity);
    game::SimOwnerPublication plain, quiet;
    game::carry_dropped_publication(plain, quiet);
    CHECK(!plain.discontinuity);
}

// #2077: one seeded schedule of the calls the game makes on a running owner. A consumer pops publications and holds,
// parks and wakes the owner while a second thread queues ops, and one of them stops it at a random point. The owner's
// hooks yield or sleep at random too. There is no race detector for Windows: what a schedule breaks shows in the checks, as a hang
// (the test's time limit) or, in the nightly ASan run, as a use-after-free.
void run_owner_schedule(const Fixture& f, jobs::JobSystem& js, uint64_t seed) {
    const int fails_before = g_fail;
    const auto jitter = [](std::mt19937_64& rng) {
        const uint64_t r = rng() % 8;
        if (r == 0) std::this_thread::sleep_for(std::chrono::microseconds(rng() % 200));
        else if (r < 5) std::this_thread::yield();
    };
    struct Payload {
        uint64_t seq = 0;
        std::vector<uint64_t> words;  // every word is seq: a torn or reused payload does not match
    };
    struct Counts {
        std::atomic<uint32_t> accepted{0}, ran{0}, cancelled{0}, foreign{0};
    };

    std::mt19937_64 rng(seed), owner_rng(seed ^ 0x9e3779b97f4a7c15ull), caller_rng(seed * 31 + 7);
    Counts counts;
    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.spec;
    cfg.max_ticks = rng() % 2 == 0 ? 0 : 1 + rng() % 24;  // half the schedules race the owner's own end
    cfg.queue_capacity = 1 + static_cast<size_t>(rng() % 3);
    cfg.block_when_full = rng() % 2 == 0;
    cfg.start_paused = rng() % 4 == 0;
    const bool lossless = cfg.block_when_full;

    game::SimOwnerHooks hooks;
    hooks.on_before_tick = [&](uint64_t, const std::function<bool()>&) { jitter(owner_rng); };
    hooks.on_publish_blocked = [&](uint64_t) { jitter(owner_rng); };
    hooks.capture_fn = [&](const game::GameSession&, jobs::JobSystem&, uint64_t seq,
                           std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string&) {
        auto p = std::make_shared<Payload>();
        p->seq = seq;
        p->words.assign(64, seq);
        jitter(owner_rng);
        out_bytes = p->words.size() * sizeof(uint64_t);
        out_payload = std::move(p);
        return true;
    };

    auto owner = std::make_unique<game::SimOwner>();
    std::string err;
    CHECK(owner->start(cfg, hooks, &err));
    if (cfg.start_paused) owner->begin_run();

    const auto queue_op = [&](std::mt19937_64& r) {
        const std::thread::id owner_tid = owner->owner_thread_id();
        const bool ok = owner->enqueue_session_op(
            [&counts, owner_tid](game::GameSession&) {
                counts.ran.fetch_add(1);
                if (std::this_thread::get_id() != owner_tid) counts.foreign.fetch_add(1);
            },
            [&counts] { counts.cancelled.fetch_add(1); });
        if (ok) counts.accepted.fetch_add(1);
        jitter(r);
    };
    const int caller_steps = 10 + static_cast<int>(caller_rng() % 40);
    const bool caller_stops = caller_rng() % 2 == 0;
    std::thread caller([&] {
        for (int i = 0; i < caller_steps; ++i) {
            if (caller_rng() % 4 == 0) owner->wake();
            queue_op(caller_rng);
        }
        if (caller_stops) owner->request_stop();
    });

    bool any = false;
    uint64_t last_popped = 0, last_latest = 0;
    const auto check_payload = [](const game::SimOwnerPublication& p) {
        const auto* c = static_cast<const Payload*>(p.payload.get());
        CHECK(c && c->seq == p.timing.sequence && c->words == std::vector<uint64_t>(64, c->seq));
    };
    const auto pop = [&] {
        const std::shared_ptr<const game::SimOwnerPublication> p = owner->pop_publication();
        if (!p) return false;
        check_payload(*p);
        const uint64_t seq = p->timing.sequence;
        CHECK(any ? (lossless ? seq == last_popped + 1 : seq > last_popped) : (!lossless || seq == 0));
        any = true;
        last_popped = seq;
        return true;
    };
    std::shared_ptr<const game::SimOwnerPublication> retained;  // a view the consumer keeps past later publications
    const int steps = 20 + static_cast<int>(rng() % 60);
    for (int i = 0; i < steps; ++i) {
        switch (rng() % 9) {
            case 0: case 1: case 2: (void)pop(); break;
            case 3:
                if (const auto latest = owner->latest_publication()) {
                    check_payload(*latest);
                    CHECK(latest->timing.sequence >= last_latest);
                    last_latest = latest->timing.sequence;
                    if (!retained) retained = latest;
                }
                break;
            case 4: owner->set_tick_hold(rng() % 2 == 0); break;
            case 5: owner->set_gate_hold(rng() % 2 == 0); break;
            case 6:
                if (owner->park(1 + static_cast<uint32_t>(rng() % 3))) {
                    const uint64_t ticks = owner->ticks_completed();
                    jitter(rng);
                    CHECK(owner->ticks_completed() == ticks);  // a parked owner does not tick
                    owner->resume_parked();
                }
                break;
            case 7: queue_op(rng); break;
            default: jitter(rng); break;
        }
    }
    if (!caller_stops) owner->request_stop();
    caller.join();
    owner->join();
    CHECK(!owner->running() && !owner->failed());
    while (pop()) {
    }
    if (retained) check_payload(*retained);
    CHECK(!owner->enqueue_session_op([](game::GameSession&) {}));
    owner.reset();
    // Every op it took either ran, on the owner's thread, or was cancelled.
    CHECK(counts.accepted.load() == counts.ran.load() + counts.cancelled.load() && counts.foreign.load() == 0);
    if (g_fail != fails_before)
        std::printf("schedule failed: alamo_game_sim_owner_exchange_tests --seed %llu\n", static_cast<unsigned long long>(seed));
}

void test_seeded_owner_schedules_2077(const Fixture& f, uint64_t only_seed) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    const size_t base_vms = lua::live_lua_vm_count();
    if (only_seed != 0) {
        run_owner_schedule(f, js, only_seed);
    } else {
        for (uint64_t seed = 1; seed <= 32 && g_fail == 0; ++seed) run_owner_schedule(f, js, seed);
    }
    CHECK(lua::live_lua_vm_count() == base_vms);
}

// #2446: cross-thread synthetic stress test for SimOwner fast_clock mode:
//  1) Queued [Begin, Reset] in CampaignPollChannel MUST NOT burst extra ticks past the trailing Reset.
//  2) Seeded concurrent fast_clock schedule with post_begin/post_reset, holds, park/resume, ops, and MediaGateFence.
void test_sim_owner_fast_clock_stress_2446(const Fixture& f, uint64_t only_seed) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    const size_t base_vms = lua::live_lua_vm_count();

    // 1. Deterministic [Begin, Reset] non-overrun check (falsifies queued-Reset TOCTOU bursts).
    {
        game::CampaignPollChannel poll_ch(16, 200, /*fast_clock=*/true);
        constexpr uint64_t kGen = 41;
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.spec;
        cfg.realtime_pacing = true;
        cfg.fast_clock = true;
        cfg.max_ticks = 0;
        cfg.queue_capacity = 4;
        cfg.session_generation = kGen;
        cfg.mode_instance = 0;
        cfg.campaign_poll = &poll_ch;

        game::SimOwnerHooks hooks;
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
        const uint32_t m = poll_ch.active_mode_instance();
        CHECK(m == 2);
        // Park so both Begin and Reset are enqueued before SimOwner drains either.
        CHECK(owner.park(500));
        CHECK(poll_ch.post_begin(kGen, m, 1, 100));
        CHECK(poll_ch.post_reset(kGen, m, 1, 100));
        CHECK(poll_ch.has_pending_reset());
        owner.resume_parked();

        const auto p1 = owner.wait_publication(1, 500);
        CHECK(p1 != nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        // Exactly 1 tick from Begin; trailing Reset must cancel any fast_clock burst beyond tick 1.
        CHECK(owner.ticks_completed() == 1);
        CHECK(!poll_ch.has_pending_reset());

        owner.request_stop();
        owner.join();
        CHECK(!owner.failed());
    }

    // 2. Seeded cross-thread stress driving fast_clock with concurrent polls, resets, holds, parks, ops, and media gates.
    const uint64_t first = only_seed ? only_seed : 1;
    const uint64_t last = only_seed ? only_seed : 12;
    for (uint64_t seed = first; seed <= last && g_fail == 0; ++seed) {
        std::mt19937_64 rng(seed ^ 0x2446a5a55a5a2446ull);
        game::CampaignPollChannel poll_ch(32, 200, /*fast_clock=*/true);
        game::MediaGateFence fence;
        constexpr uint64_t kGen = 50;

        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.spec;
        cfg.realtime_pacing = true;
        cfg.fast_clock = true;
        cfg.max_ticks = 0;
        cfg.queue_capacity = 4;
        cfg.session_generation = kGen;
        cfg.mode_instance = 0;
        cfg.campaign_poll = &poll_ch;
        cfg.media_gate = &fence;

        game::SimOwnerHooks hooks;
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
        const uint32_t m = poll_ch.active_mode_instance();
        std::atomic<bool> stop_driver{false};
        std::atomic<uint32_t> ops_ran{0};

        std::thread driver([&] {
            std::mt19937_64 drng(seed ^ 0x9e3779b97f4a7c15ull);
            uint64_t frame = 1;
            for (int step = 0; step < 40 && !stop_driver.load(std::memory_order_acquire); ++step) {
                const uint64_t action = drng() % 6;
                if (action <= 2) {
                    (void)poll_ch.post_begin(kGen, m, frame, static_cast<uint32_t>(frame * 16));
                    (void)poll_ch.post_after_present(kGen, m, frame, static_cast<uint32_t>(frame * 16 + 2));
                    ++frame;
                } else if (action == 3) {
                    (void)poll_ch.post_reset(kGen, m, frame, static_cast<uint32_t>(frame * 16));
                } else if (action == 4) {
                    (void)owner.enqueue_session_op([&](game::GameSession&) { ops_ran.fetch_add(1); });
                } else {
                    const game::MediaGateOpId op =
                        fence.open_gate(game::MediaGateRequest::pausing_movie(kGen, m, 0, "Fast_Gate"));
                    if (op != game::kNoMediaGateOpId) {
                        std::this_thread::sleep_for(std::chrono::microseconds(200));
                        (void)fence.supply_feedback_and_ack(op, kGen, m, game::make_movie_done_feedback("Fast_Gate"));
                    }
                }
                if ((drng() % 3) == 0) std::this_thread::yield();
            }
        });

        for (int i = 0; i < 24; ++i) {
            while (owner.pop_publication()) {
            }
            const uint64_t op = rng() % 4;
            if (op == 0) {
                owner.set_tick_hold(true);
                std::this_thread::sleep_for(std::chrono::microseconds(300));
                owner.set_tick_hold(false);
            } else if (op == 1) {
                CHECK(owner.park(500));
                owner.resume_parked();
            } else {
                std::this_thread::sleep_for(std::chrono::microseconds(300));
            }
        }
        stop_driver.store(true, std::memory_order_release);
        driver.join();
        owner.set_tick_hold(false);
        owner.request_stop();
        owner.join();
        CHECK(!owner.running() && !owner.failed());
    }
    CHECK(lua::live_lua_vm_count() == base_vms);
}
}  // namespace

ALAMO_TEST_MAIN_ARGS("alamo_game_sim_owner_exchange_tests") {
    // --seed N: test_seeded_owner_schedules_2077 makes only that seed's choices (its failure prints the seed). The threads
    // still interleave as they please, so a failure may take a few runs to come back.
    const uint64_t only_seed = argc == 3 && std::string_view(argv[1]) == "--seed" ? std::strtoull(argv[2], nullptr, 10) : 0;
    test_dropped_discontinuity_carries_2071();
    Fixture f;
    CHECK(make_fixture(f));
    if (!g_fail) {
        test_capture_failure_keeps_last_complete_view(f);
        test_cancel_during_pacing_wait(f);
        test_cancel_during_full_queue_publication(f);
        test_held_tick_with_full_queue_responsive_pumping_and_cancel(f);
        test_shared_profiler_guard_mid_run(f);
        test_deferred_initial_capture_guards(f);
        test_admission_bounded_requests_bytes_and_reply_retention(f);
        test_admission_gameplay_feedback_no_overtaking_and_cancel(f);
        test_admission_feedback_reconciled_before_next_frame_input(f);  // #2035
        test_sim_owner_minimized_and_saturated_admission_cancel(f);
        test_sim_owner_media_gate_fence_and_cancel_1927(f);
        test_monotonic_active_mode_instance_1937(f);
        test_sim_owner_campaign_poll_zero_frame_responsiveness_1937(f);
        test_sim_owner_galaxy_battle_mode_transition_1937(f);
        test_seeded_owner_schedules_2077(f, only_seed);
        test_sim_owner_fast_clock_stress_2446(f, only_seed);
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
