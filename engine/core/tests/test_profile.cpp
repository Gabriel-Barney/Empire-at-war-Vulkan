// OPT1 / #1918 profiler: zones, laps, ring wrap, threads, workload isolation, mid-tick toggles, percentile report.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <latch>
#include <thread>
#include <vector>

#include "alamo/core/profile.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

namespace {
using ::alamo::test::g_fail;

using namespace alamo::profile;

void busy_ms(int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
    }
}

void test_registry() {
    const ZoneId a = register_zone("test.a");
    const ZoneId b = register_zone("test.b");
    CHECK(a != kNoZone && b != kNoZone && a != b);
    CHECK(register_zone("test.a") == a);
    CHECK(std::string(zone_name(b)) == "test.b");
}

void test_disabled_is_inert() {
    stop();
    CHECK(!enabled());
    begin_tick(1);
    {
        ALAMO_PROFILE_SCOPE("test.disabled");
        busy_ms(1);
    }
    end_tick();
    start(8);
    begin_tick(2);
    end_tick();
    const auto snap = snapshot();
    CHECK(snap.size() == 1);
    CHECK(snap[0].zone_ns[register_zone("test.disabled")] == 0);  // the disabled scope left nothing behind
    stop();
}

void test_scope_and_lap() {
    start(8);
    const ZoneId z = register_zone("test.scope");
    begin_tick(10);
    {
        Scope s(z);
        busy_ms(3);
    }
    busy_ms(2);
    lap("test.lap");
    end_tick();
    const auto snap = snapshot();
    CHECK(snap.size() == 1);
    CHECK(snap[0].frame == 10);
    CHECK(snap[0].zone_ns[z] >= 2'500'000u);
    CHECK(snap[0].zone_ns[register_zone("test.lap")] >= 4'500'000u);  // lap covers the scope and the busy wait
    CHECK(snap[0].total_ns >= snap[0].zone_ns[register_zone("test.lap")]);
    stop();
}

void test_steps() {  // sp0: consecutive steps charge each section to its own zone; disabled at construction = inert
    start(8);
    begin_tick(20);
    {
        Steps steps;
        busy_ms(2);
        ALAMO_PROFILE_STEP(steps, "test.step.a");
        busy_ms(3);
        ALAMO_PROFILE_STEP(steps, "test.step.b");
    }
    end_tick();
    stop();
    {
        Steps off;  // constructed while disabled
        ALAMO_PROFILE_STEP(off, "test.step.off");
    }
    const auto snap = snapshot();
    CHECK(snap.size() == 1);
    const uint32_t a = snap[0].zone_ns[register_zone("test.step.a")];
    const uint32_t b = snap[0].zone_ns[register_zone("test.step.b")];
    CHECK(a >= 1'500'000u);
    CHECK(b >= 2'500'000u);
    CHECK(snap[0].zone_ns[register_zone("test.step.off")] == 0);
}

void test_ring_wrap() {
    start(4);
    for (uint64_t f = 0; f < 10; ++f) {
        begin_tick(f);
        end_tick();
    }
    CHECK(ticks_recorded() == 10);
    const auto snap = snapshot();
    CHECK(snap.size() == 4);
    CHECK(snap.front().frame == 6 && snap.back().frame == 9);
    const auto newest = snapshot(2);  // the newest two, oldest first
    CHECK(newest.size() == 2 && newest.front().frame == 8 && newest.back().frame == 9);
    CHECK(snapshot(0).empty());
    stop();
}

void test_threads_sum_exactly() {
    start(4);
    const ZoneId z = register_zone("test.threads");
    begin_tick(0);
    std::vector<std::thread> th;
    for (int t = 0; t < 8; ++t)
        th.emplace_back([z] {
            for (int i = 0; i < 1000; ++i) add_zone_ns(z, 1000);
            add_busy_ns(3, 500);
        });
    for (auto& t : th) t.join();
    end_tick();
    const auto snap = snapshot();
    CHECK(snap.size() == 1);
    CHECK(snap[0].zone_ns[z] == 8u * 1000u * 1000u);
    CHECK(snap[0].busy_ns[3] == 8u * 500u);
    stop();
}

void test_report() {
    const ZoneId z = register_zone("test.report");
    std::vector<TickRecord> ticks(100);
    for (uint32_t i = 0; i < 100; ++i) {
        ticks[i].frame = i;
        ticks[i].total_ns = (i + 1) * 1'000'000u;  // 1..100 ms
        ticks[i].zone_ns[z] = i == 99 ? 90'000'000u : 0u;
        ticks[i].busy_ns[1] = 500'000u;
    }
    const Report r = build_report(ticks, 1000.0 / 30.0, 3);
    CHECK(r.ticks == 100);
    CHECK(r.p50_ms == 51.0);
    CHECK(r.p99_ms == 100.0);
    CHECK(r.max_ms == 100.0);
    CHECK(r.over_budget == 67);  // 34..100 ms exceed 33.33 ms
    CHECK(r.worst.size() == 3 && r.worst[0].frame == 99 && r.worst[0].total_ms == 100.0);
    CHECK(!r.worst[0].top.empty() && r.worst[0].top[0].first == "test.report");
    bool found = false;
    for (const ZoneStat& zs : r.zones)
        if (zs.name == "test.report") {
            found = true;
            CHECK(zs.active_ticks == 1 && zs.max_ms == 90.0 && zs.p50_ms == 0.0);
        }
    CHECK(found);
    CHECK(r.busy_share.size() == 2 && r.busy_share[0] == 0.0 && r.busy_share[1] > 0.0);
    CHECK(!format_report(r).empty());
    CHECK(build_report({}).ticks == 0);
}

void test_modes_and_timestamps() {
    CHECK(std::string(mode_name(Mode::Galactic)) == "galactic");
    CHECK(std::string(mode_name(Mode::SpaceBattle)) == "space");
    CHECK(std::string(mode_name(Mode::LandBattle)) == "land");
    CHECK(std::string(mode_name(Mode::Menu)) == "menu/load");
    CHECK(std::string(mode_name(Mode::Unknown)) == "unknown");

    start(16);
    CHECK(ring_capacity() == 16);
    const ZoneId zg = register_zone("test.gal");
    const ZoneId zs = register_zone("test.space");
    begin_tick(1, Mode::Galactic);
    add_zone_ns(zg, 4'000'000);
    end_tick();
    begin_tick(2, Mode::SpaceBattle);
    add_zone_ns(zs, 12'000'000);
    end_tick();
    begin_tick(3, Mode::LandBattle);
    add_zone_ns(zs, 8'000'000);
    end_tick();
    stop();

    const auto snap = snapshot();
    CHECK(snap.size() == 3);
    CHECK(snap[0].mode == Mode::Galactic && snap[0].start_ns > 0);
    CHECK(snap[1].mode == Mode::SpaceBattle && snap[1].start_ns >= snap[0].start_ns);
    CHECK(snap[2].mode == Mode::LandBattle && snap[2].start_ns >= snap[1].start_ns);

    const auto per_mode = build_mode_reports(snap);
    CHECK(per_mode.size() == 3);
    CHECK(per_mode[0].mode == Mode::Galactic && per_mode[0].report.ticks == 1 && per_mode[0].report.mode == Mode::Galactic);
    CHECK(per_mode[1].mode == Mode::SpaceBattle && per_mode[1].report.ticks == 1 && per_mode[1].report.mode == Mode::SpaceBattle);
    CHECK(per_mode[2].mode == Mode::LandBattle && per_mode[2].report.ticks == 1 && per_mode[2].report.mode == Mode::LandBattle);

    const std::string text = format_mode_reports(snap);
    CHECK(text.find("=== tick profile: 3 ticks") != std::string::npos);
    CHECK(text.find("=== tick profile [galactic]: 1 ticks") != std::string::npos);
    CHECK(text.find("=== tick profile [space]: 1 ticks") != std::string::npos);
    CHECK(text.find("=== tick profile [land]: 1 ticks") != std::string::npos);

    // Single-mode run labels the header directly without duplicating the section.
    std::vector<TickRecord> single = {snap[1]};
    const std::string single_text = format_mode_reports(single);
    CHECK(single_text.find("=== tick profile [space]: 1 ticks") != std::string::npos);
    CHECK(single_text.find("=== tick profile: 1 ticks") == std::string::npos);
    CHECK(snap[0].end_ns >= snap[0].start_ns);
    CHECK(snap[1].end_ns >= snap[1].start_ns);
    CHECK(snap[2].end_ns >= snap[2].start_ns);
}

void test_workload_isolation_across_tick_reset_and_rollover() {
    CHECK(std::string(workload_name(Workload::Simulation)) == "simulation");
    CHECK(std::string(workload_name(Workload::Render)) == "render");
    CHECK(std::string(workload_name(Workload::Streaming)) == "streaming");
    CHECK(current_workload() == Workload::Simulation);

    const ZoneId z_sim = register_zone("iso.sim");
    const ZoneId z_ren = register_zone("iso.render");
    const ZoneId z_str = register_zone("iso.stream");
    const ZoneId z_nested = register_zone("iso.nested_render");

    reset_workload(Workload::Render);
    reset_workload(Workload::Streaming);
    const uint64_t ren_epoch_before = workload_snapshot(Workload::Render).reset_epoch;
    const uint64_t str_epoch_before = workload_snapshot(Workload::Streaming).reset_epoch;

    start(4);  // small ring: 24 ticks force 6 full rollovers
    const uint64_t sim_epoch_before = workload_snapshot(Workload::Simulation).reset_epoch;

    constexpr uint32_t kSlots = 4;
    constexpr uint32_t kJobsPerSlot = 200;
    constexpr int64_t kRenderZoneNs = 1'300;
    constexpr int64_t kRenderBusyNs = 700;
    constexpr int64_t kStreamZoneNs = 2'100;
    constexpr int64_t kStreamBusyNs = 900;
    constexpr int64_t kNestedRenderNs = 400;

    std::atomic<bool> go{false};
    std::atomic<uint32_t> ready{0};
    std::vector<std::thread> workers;

    // Render pool threads using slots 0..3 (identical slot numbers to Simulation).
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
        workers.emplace_back([&, slot] {
            WorkloadScope scope(Workload::Render);
            ready.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            for (uint32_t i = 0; i < kJobsPerSlot; ++i) {
                add_zone_ns(z_ren, kRenderZoneNs);
                add_busy_ns(slot, kRenderBusyNs);
                if ((i & 15u) == 0) std::this_thread::yield();
            }
        });
    }

    // Streaming pool threads using identical slots 0..3, including nested WorkloadScope transitions.
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
        workers.emplace_back([&, slot] {
            WorkloadScope scope(Workload::Streaming);
            ready.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            for (uint32_t i = 0; i < kJobsPerSlot; ++i) {
                // Nested scope emulating a wait that runs a render job once, then restores Streaming.
                {
                    WorkloadScope nested(Workload::Render);
                    add_zone_ns(z_nested, kNestedRenderNs);
                }
                if (current_workload() == Workload::Streaming) {
                    add_zone_ns(z_str, kStreamZoneNs);
                    add_busy_ns(slot, kStreamBusyNs);
                }
                if ((i & 15u) == 0) std::this_thread::yield();
            }
        });
    }

    while (ready.load(std::memory_order_acquire) < kSlots * 2u) std::this_thread::yield();
    go.store(true, std::memory_order_release);

    for (uint64_t f = 0; f < 24; ++f) {
        begin_tick(f, Mode::SpaceBattle);
        add_zone_ns(z_sim, static_cast<int64_t>((f + 1) * 1000));
        for (uint32_t slot = 0; slot < kSlots; ++slot)
            add_busy_ns(slot, static_cast<int64_t>((f + 1) * 100 + slot));
        std::this_thread::yield();
        end_tick();
    }

    for (std::thread& t : workers) t.join();

    const auto sim_snap = snapshot();
    const WorkloadSnapshot ren_snap = workload_snapshot(Workload::Render);
    const WorkloadSnapshot str_snap = workload_snapshot(Workload::Streaming);
    const WorkloadSnapshot sim_ws = workload_snapshot(Workload::Simulation);

    // begin_tick() reset Simulation on every tick, and NEVER reset Render or Streaming.
    CHECK(sim_ws.reset_epoch >= sim_epoch_before + 24);
    CHECK(ren_snap.reset_epoch == ren_epoch_before);
    CHECK(str_snap.reset_epoch == str_epoch_before);

    // Every Render and Streaming job was attributed exactly once to its original workload.
    CHECK(ren_snap.zone_ns[z_ren] == static_cast<uint64_t>(kSlots) * kJobsPerSlot * kRenderZoneNs);
    CHECK(ren_snap.zone_ns[z_nested] == static_cast<uint64_t>(kSlots) * kJobsPerSlot * kNestedRenderNs);
    CHECK(ren_snap.zone_ns[z_str] == 0 && ren_snap.zone_ns[z_sim] == 0);
    CHECK(str_snap.zone_ns[z_str] == static_cast<uint64_t>(kSlots) * kJobsPerSlot * kStreamZoneNs);
    CHECK(str_snap.zone_ns[z_ren] == 0 && str_snap.zone_ns[z_nested] == 0 && str_snap.zone_ns[z_sim] == 0);
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
        CHECK(ren_snap.busy_ns[slot] == static_cast<uint64_t>(kJobsPerSlot) * kRenderBusyNs);
        CHECK(str_snap.busy_ns[slot] == static_cast<uint64_t>(kJobsPerSlot) * kStreamBusyNs);
    }

    // Simulation records rolled over cleanly and were completely unaffected by Render / Streaming.
    CHECK(ticks_recorded() == 24);
    CHECK(sim_snap.size() == 4);
    for (size_t i = 0; i < sim_snap.size(); ++i) {
        const uint64_t f = 20 + i;
        CHECK(sim_snap[i].frame == f);
        CHECK(sim_snap[i].start_ns > 0 && sim_snap[i].end_ns >= sim_snap[i].start_ns);
        CHECK(sim_snap[i].zone_ns[z_sim] == static_cast<uint32_t>((f + 1) * 1000));
        CHECK(sim_snap[i].zone_ns[z_ren] == 0);
        CHECK(sim_snap[i].zone_ns[z_str] == 0);
        CHECK(sim_snap[i].zone_ns[z_nested] == 0);
        for (uint32_t slot = 0; slot < kSlots; ++slot)
            CHECK(sim_snap[i].busy_ns[slot] == static_cast<uint32_t>((f + 1) * 100 + slot));
    }
    stop();
}

void test_toggle_capture_mid_tick_and_ring_wrap() {
    const ZoneId za = register_zone("toggle.a");
    const ZoneId zb = register_zone("toggle.b");

    // 1. Deterministic mid-tick stop() and mid-tick start().
    start(4);
    for (uint64_t f = 0; f < 6; ++f) {
        begin_tick(f);
        add_zone_ns(za, static_cast<int64_t>((f + 1) * 1000));
        add_zone_ns(zb, static_cast<int64_t>((f + 1) * 2000));
        add_busy_ns(2, static_cast<int64_t>((f + 1) * 300));
        end_tick();
    }
    CHECK(ticks_recorded() == 6);

    // Begin tick 6, stop() mid-tick from another thread, then close tick 6: tick 6 must be discarded cleanly.
    begin_tick(6);
    add_zone_ns(za, 555'000);
    std::thread([] { stop(); }).join();
    CHECK(!enabled());
    const auto during_stop = snapshot();
    CHECK(during_stop.size() == 4 && during_stop.front().frame == 2 && during_stop.back().frame == 5);
    end_tick();
    CHECK(ticks_recorded() == 6);
    const auto after_stop = snapshot();
    CHECK(after_stop.size() == 4 && after_stop.front().frame == 2 && after_stop.back().frame == 5);

    // Begin tick 7 while OFF, start(4) mid-tick from another thread, add work, close tick 7: no partial tick or leak.
    begin_tick(7);
    std::thread([] { start(4); }).join();
    CHECK(enabled());
    add_zone_ns(za, 888'000);
    end_tick();
    CHECK(ticks_recorded() == 0);
    CHECK(snapshot().empty());

    // Tick 8 starts cleanly in the new session with zero leakage from tick 7.
    begin_tick(8);
    add_zone_ns(za, 123'000);
    add_zone_ns(zb, 246'000);
    end_tick();
    const auto clean = snapshot();
    CHECK(clean.size() == 1 && clean[0].frame == 8);
    CHECK(clean[0].zone_ns[za] == 123'000 && clean[0].zone_ns[zb] == 246'000);

    // 2. Concurrent stress: sim ticks wrapping a 4-slot ring while toggler flips start/stop and reader snapshots.
    std::atomic<bool> sim_done{false};
    std::atomic<bool> torn_or_dup{false};
    std::latch first_read{1};
    const auto record_tick = [&](uint64_t f) {
        begin_tick(f, Mode::Galactic);
        add_zone_ns(za, static_cast<int64_t>((f + 1) * 1000));
        add_zone_ns(zb, static_cast<int64_t>((f + 1) * 2000));
        add_busy_ns(2, static_cast<int64_t>((f + 1) * 300));
        if ((f & 7u) == 0) std::this_thread::yield();
        end_tick();
    };

    // Publish a stress tick before the reader can see the previous session's tick 8.
    start(4);
    record_tick(0);

    std::thread reader([&] {
        bool first = true;
        uint64_t seen_session = 0;
        uint64_t seen_closed = 0;
        uint64_t last_frame = 0;
        bool have_frame = false;
        while (!sim_done.load(std::memory_order_acquire)) {
            const PublishedSnapshot full = snapshot_completed();
            for (size_t i = 0; i < full.ticks.size(); ++i) {
                const TickRecord& r = full.ticks[i];
                if (r.zone_ns[za] != static_cast<uint32_t>((r.frame + 1) * 1000) ||
                    r.zone_ns[zb] != static_cast<uint32_t>((r.frame + 1) * 2000) ||
                    r.busy_ns[2] != static_cast<uint32_t>((r.frame + 1) * 300) ||
                    r.start_ns == 0 || r.end_ns < r.start_ns) {
                    torn_or_dup.store(true, std::memory_order_release);
                }
                if (i > 0 && r.frame <= full.ticks[i - 1].frame)
                    torn_or_dup.store(true, std::memory_order_release);
            }
            const PublishedSnapshot inc = snapshot_since(seen_session, seen_closed);
            if (inc.session != seen_session) {
                seen_session = inc.session;
                have_frame = false;
            }
            seen_closed = inc.closed_ticks;
            for (const TickRecord& r : inc.ticks) {
                if (have_frame && r.frame <= last_frame) torn_or_dup.store(true, std::memory_order_release);
                last_frame = r.frame;
                have_frame = true;
            }
            if (first) {
                CHECK(full.ticks.size() == 1 && full.ticks.front().frame == 0);
                first = false;
                first_read.count_down();
            }
        }
    });

    first_read.wait();
    std::thread toggler([&] {
        for (int i = 0; i < 40 && !sim_done.load(std::memory_order_acquire); ++i) {
            if ((i & 1) == 0) stop();
            else start(4);
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
    });

    for (uint64_t f = 1; f < 300; ++f) record_tick(f);
    sim_done.store(true, std::memory_order_release);
    toggler.join();
    reader.join();
    CHECK(!torn_or_dup.load(std::memory_order_acquire));
    stop();
}

void test_delayed_tick_snapshots_remain_stable() {
    const ZoneId z_ai = register_zone("delay.ai");
    start(8);
    for (uint64_t f = 10; f <= 12; ++f) {
        begin_tick(f, Mode::LandBattle);
        add_zone_ns(z_ai, static_cast<int64_t>(f * 10'000));
        add_busy_ns(1, static_cast<int64_t>(f * 5'000));
        end_tick();
    }
    const PublishedSnapshot base = snapshot_completed();
    CHECK(base.closed_ticks == 3 && base.ticks.size() == 3);

    // Delay tick 13 around collection while AI work continues accumulating inside tick 13.
    std::atomic<bool> in_tick{false};
    std::atomic<bool> release{false};
    std::thread sim_owner([&] {
        WorkloadScope sim_scope(Workload::Simulation);
        begin_tick(13, Mode::LandBattle);
        add_zone_ns(z_ai, 40'000);
        in_tick.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) {
            add_zone_ns(z_ai, 100);
            std::this_thread::yield();
        }
        add_busy_ns(1, 65'000);
        end_tick();
    });

    while (!in_tick.load(std::memory_order_acquire)) std::this_thread::yield();

    // Repeated snapshots while tick 13 is delayed must stay identical to the completed baseline.
    for (int i = 0; i < 20; ++i) {
        const PublishedSnapshot cur = snapshot_completed();
        CHECK(cur.session == base.session);
        CHECK(cur.closed_ticks == base.closed_ticks);
        CHECK(cur.ticks.size() == base.ticks.size());
        for (size_t k = 0; k < base.ticks.size(); ++k) {
            CHECK(cur.ticks[k].frame == base.ticks[k].frame);
            CHECK(cur.ticks[k].start_ns == base.ticks[k].start_ns);
            CHECK(cur.ticks[k].end_ns == base.ticks[k].end_ns);
            CHECK(cur.ticks[k].total_ns == base.ticks[k].total_ns);
            CHECK(cur.ticks[k].zone_ns[z_ai] == base.ticks[k].zone_ns[z_ai]);
            CHECK(cur.ticks[k].busy_ns[1] == base.ticks[k].busy_ns[1]);
        }
        const PublishedSnapshot delta = snapshot_since(base.session, base.closed_ticks);
        CHECK(delta.ticks.empty());
        std::this_thread::yield();
    }

    release.store(true, std::memory_order_release);
    sim_owner.join();

    const PublishedSnapshot delta = snapshot_since(base.session, base.closed_ticks);
    CHECK(delta.closed_ticks == 4 && delta.ticks.size() == 1);
    CHECK(delta.ticks[0].frame == 13);
    CHECK(delta.ticks[0].start_ns >= base.ticks.back().end_ns);
    CHECK(delta.ticks[0].end_ns >= delta.ticks[0].start_ns);
    CHECK(delta.ticks[0].zone_ns[z_ai] >= 40'000u);
    CHECK(delta.ticks[0].busy_ns[1] == 65'000u);
    stop();
}
}  // namespace

ALAMO_TEST_MAIN("alamo_core_profile_tests") {
    test_registry();
    test_disabled_is_inert();
    test_scope_and_lap();
    test_steps();
    test_ring_wrap();
    test_threads_sum_exactly();
    test_report();
    test_modes_and_timestamps();
    test_workload_isolation_across_tick_reset_and_rollover();
    test_toggle_capture_mid_tick_and_ring_wrap();
    test_delayed_tick_snapshots_remain_stable();
    if (g_fail) {
        std::printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("profile tests OK\n");
    return 0;
}
