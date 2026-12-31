// alamo_game_frame_overlay_tests: per-mode frame/GPU reporting, worst-frame hitch context,
// Shift+F11 live capture windowing, GPU slot patching, completed-record isolation, and Chrome Trace / Perfetto JSON export;
// #2011 the frame-rate figures, the frame-time graph, and where the panel, the badge and the toast sit.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "../app/frame_overlay.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/ui/hud_font.hpp"

namespace {
using ::alamo::test::g_fail;
using namespace alamo;
using namespace alamo_game_app;

FrameTimes make_frame(uint64_t idx, profile::Mode mode, float frame_ms, int64_t start_ns) {
    FrameTimes f;
    f.frame_index = idx;
    f.sim_tick = idx / 2;
    f.start_ns = start_ns;
    f.mode = mode;
    f.frame = frame_ms;
    f.input = 0.5f;
    f.sim = frame_ms * 0.35f;
    f.snapshot = frame_ms * 0.10f;
    f.pre_frame = 0.3f;
    f.prepare = frame_ms * 0.15f;
    f.world_render = frame_ms * 0.25f;
    f.hud_feed = 0.8f;
    f.hud_build = 0.6f;
    f.hud_record = 0.4f;
    f.render = f.pre_frame + f.prepare + f.world_render + f.hud_feed + f.hud_build + f.hud_record + 1.0f;
    f.audio = 0.2f;
    f.wait_acquire = 0.6f;
    f.wait_present = 0.4f;
    f.wait = f.wait_acquire + f.wait_present;
    f.draws = 240;
    f.draw_calls = 95;
    f.instances = 120;
    f.units = 48;
    f.particles = 1500;
    f.ticks_ran = 1;
    f.settled = true;
    return f;
}

void test_per_mode_report_and_hitches() {
    FrameOverlay ov;
    ov.set_log(true);
    ov.set_gpu_init(true, 2);

    const int64_t t0 = 10'000'000'000ll;
    FrameTimes g0 = make_frame(1, profile::Mode::Galactic, 12.0f, t0);
    FrameTimes s0 = make_frame(2, profile::Mode::SpaceBattle, 48.5f, t0 + 16'000'000ll);
    s0.settled = false;
    s0.pending_pso = 3;
    s0.pending_assets = 2;
    FrameTimes l0 = make_frame(3, profile::Mode::LandBattle, 22.0f, t0 + 64'500'000ll);

    // Frame 1 uses GPU slot 0, frame 2 uses GPU slot 1.
    ov.mark_gpu_slot(0, g0.frame_index, g0.start_ns, g0.mode);
    ov.add_frame(g0);
    ov.mark_gpu_slot(1, s0.frame_index, s0.start_ns, s0.mode);
    ov.add_frame(s0);
    // Slot 0 finishes before frame 3 is recorded.
    ov.record_gpu_slot(0, {{"frame", 4.2f}, {"world", 0.5f}, {"scene", 2.9f}, {"hud", 0.4f}});
    ov.add_frame(l0);
    ov.record_gpu_slot(1, {{"frame", 19.7f}, {"scene", 14.1f}, {"post", 3.2f}, {"hud", 0.5f}});

    CHECK(ov.logged_frames().size() == 3);
    CHECK(ov.logged_frames()[0].gpu_frame > 4.1f && ov.logged_frames()[0].gpu_frame < 4.3f);
    CHECK(ov.logged_frames()[1].gpu_frame > 19.6f && ov.logged_frames()[1].gpu_frame < 19.8f);
    CHECK(ov.logged_frames()[2].gpu_frame < 0.0f);

    const std::string rep = ov.report(33.33, 5);
    CHECK(rep.find("=== alamo_game frames: 3") != std::string::npos);
    CHECK(rep.find("=== alamo_game frames [galactic]: 1") != std::string::npos);
    CHECK(rep.find("=== alamo_game frames [space]: 1") != std::string::npos);
    CHECK(rep.find("=== alamo_game frames [land]: 1") != std::string::npos);
    CHECK(rep.find("gpu pass (ms)") != std::string::npos);
    CHECK(rep.find("hud_feed") != std::string::npos);
    CHECK(rep.find("snapshot") != std::string::npos);
    CHECK(rep.find("wait_acquire") != std::string::npos);
    CHECK(rep.find("streaming(pso=3 assets=2)") != std::string::npos);
    CHECK(rep.find("gpu=19.70") != std::string::npos);
}

void test_live_capture_and_chrome_trace() {
    profile::stop();
    FrameOverlay ov;
    CHECK(!ov.capturing());
    CHECK(!ov.visible(1.0));

    ov.begin_capture(10.0);
    CHECK(ov.capturing());
    CHECK(ov.visible(10.5));
    CHECK(profile::enabled());
    CHECK(profile::ring_capacity() >= 65536u);

    ov.set_gpu_init(true, 2);
    const int64_t t0 = profile::now_ns();
    profile::begin_tick(101, profile::Mode::SpaceBattle);
    const profile::ZoneId z = profile::register_zone("test.trace_zone");
    profile::add_zone_ns(z, 2'500'000);
    profile::end_tick();

    FrameTimes f = make_frame(50, profile::Mode::SpaceBattle, 18.0f, t0);
    ov.mark_gpu_slot(0, f.frame_index, f.start_ns, f.mode);
    ov.add_frame(f);
    ov.record_gpu_slot(0, {{"frame", 7.5f}, {"scene", 5.2f}, {"scene.opaque", 4.1f}, {"hud", 0.6f}});

    const FrameOverlay::CaptureData cap = ov.end_capture(12.5, false);
    CHECK(!ov.capturing());
    CHECK(!profile::enabled());  // stopped cleanly because overlay wasn't shown and --profile was off
    CHECK(cap.duration_s >= 2.4 && cap.duration_s <= 2.6);
    CHECK(cap.frames.size() == 1);
    CHECK(cap.gpu.size() == 1);
    CHECK(cap.ticks.size() == 1 && cap.ticks[0].frame == 101 && cap.ticks[0].mode == profile::Mode::SpaceBattle);
    CHECK(cap.frames[0].gpu_frame > 7.4f && cap.frames[0].gpu_frame < 7.6f);

    const std::string trace = FrameOverlay::format_chrome_trace(cap.frames, cap.gpu, cap.ticks);
    CHECK(trace.rfind("{\"traceEvents\":[\n", 0) == 0);
    CHECK(trace.find("\"Host Frame\"") != std::string::npos);
    CHECK(trace.find("\"Sim Ticks\"") != std::string::npos);
    CHECK(trace.find("\"GPU\"") != std::string::npos);
    CHECK(trace.find("\"frame [space]\"") != std::string::npos);
    CHECK(trace.find("\"world_render\"") != std::string::npos);
    // Track 3 GPU event preserves integer "frame":50 and emits "gpu_frame_ms" instead of a duplicate "frame" key.
    const size_t gpu_pos = trace.find("\"gpu [space]\"");
    CHECK(gpu_pos != std::string::npos);
    const size_t gpu_line_end = trace.find('\n', gpu_pos);
    const std::string gpu_line = trace.substr(gpu_pos, gpu_line_end == std::string::npos ? std::string::npos : gpu_line_end - gpu_pos);
    const size_t first_frame_key = gpu_line.find("\"frame\":");
    CHECK(first_frame_key != std::string::npos);
    CHECK(gpu_line.find("\"frame\":50,") != std::string::npos);
    CHECK(gpu_line.find("\"frame\":", first_frame_key + 1) == std::string::npos);
    CHECK(gpu_line.find("\"gpu_frame_ms\":7.500") != std::string::npos);
    // A nested scope is listed with the frame but has no span of its own next to its parent.
    CHECK(trace.find("\"scene.opaque\":4.100") != std::string::npos);
    CHECK(trace.find("\"name\":\"scene\"") != std::string::npos);
    CHECK(trace.find("\"name\":\"scene.opaque\"") == std::string::npos);
    CHECK(trace.find("\"tick [space]\"") != std::string::npos);
    CHECK(trace.find("\"test.trace_zone\"") != std::string::npos);
    CHECK(trace.find("\"gpu [space]\"") != std::string::npos);
    CHECK(trace.find("\"Scene\"") != std::string::npos);
    CHECK(trace.find("\"Streaming\"") != std::string::npos);
    CHECK(trace.find("\n]}\n") != std::string::npos);

    ov.set_status("saved test", 18.0);
    CHECK(ov.visible(15.0));
    CHECK(!ov.visible(19.0));
}

void test_f11_completed_records_and_delayed_tick() {
    profile::stop();
    FrameOverlay ov;
    ov.set_shown(true, false);
    CHECK(ov.shown() && profile::enabled());

    const profile::ZoneId z_sim = profile::register_zone("overlay.sim");
    const profile::ZoneId z_ren = profile::register_zone("overlay.render");
    const profile::ZoneId z_str = profile::register_zone("overlay.stream");

    for (uint64_t f = 1; f <= 2; ++f) {
        profile::begin_tick(f, profile::Mode::SpaceBattle);
        profile::add_zone_ns(z_sim, static_cast<int64_t>(f * 1'000'000));
        profile::end_tick();
    }
    ov.read_ticks();
    CHECK(ov.recent_ticks().size() == 2);
    CHECK(ov.recent_ticks()[0].frame == 1 && ov.recent_ticks()[1].frame == 2);
    CHECK(ov.recent_ticks()[0].start_ns > 0 && ov.recent_ticks()[0].end_ns >= ov.recent_ticks()[0].start_ns);
    CHECK(ov.recent_ticks()[1].start_ns >= ov.recent_ticks()[0].end_ns);

    // Delay tick 3 on a sim thread while F11 reads repeatedly and render/streaming work runs concurrently.
    std::atomic<bool> tick3_in_flight{false};
    std::atomic<bool> tick3_release{false};
    std::thread sim_thread([&] {
        const profile::WorkloadScope sim_scope(profile::Workload::Simulation);
        profile::begin_tick(3, profile::Mode::SpaceBattle);
        profile::add_zone_ns(z_sim, 3'500'000);
        tick3_in_flight.store(true, std::memory_order_release);
        while (!tick3_release.load(std::memory_order_acquire)) std::this_thread::yield();
        profile::end_tick();
    });
    while (!tick3_in_flight.load(std::memory_order_acquire)) std::this_thread::yield();

    {
        const profile::WorkloadScope ren_scope(profile::Workload::Render);
        profile::add_zone_ns(z_ren, 99'000'000);
    }
    {
        const profile::WorkloadScope str_scope(profile::Workload::Streaming);
        profile::add_zone_ns(z_str, 88'000'000);
    }

    for (int i = 0; i < 8; ++i) {
        ov.read_ticks();
        CHECK(ov.recent_ticks().size() == 2);
        CHECK(ov.recent_ticks().back().frame == 2);
    }

    tick3_release.store(true, std::memory_order_release);
    sim_thread.join();

    ov.read_ticks();
    CHECK(ov.recent_ticks().size() == 3);
    CHECK(ov.recent_ticks()[2].frame == 3);
    CHECK(ov.recent_ticks()[2].worst == z_sim);
    CHECK(ov.recent_ticks()[2].worst_ns == 3'500'000u);
    CHECK(ov.recent_ticks()[2].end_ns >= ov.recent_ticks()[2].start_ns);

    // Repeated reads after completion must not duplicate tick 3.
    ov.read_ticks();
    CHECK(ov.recent_ticks().size() == 3);

    ov.set_shown(false, false);
    CHECK(!profile::enabled());
}

void test_shift_f11_mid_tick_toggle_and_clock_correlation() {
    profile::stop();
    FrameOverlay ov;
    const profile::ZoneId z_sim = profile::register_zone("overlay.corr_sim");

    // Start tick 200 while capture is OFF, toggle Shift+F11 ON mid-tick -> tick 200 must not leak into capture.
    std::atomic<bool> t200_started{false};
    std::atomic<bool> t200_release{false};
    std::thread sim_early([&] {
        const profile::WorkloadScope sim_scope(profile::Workload::Simulation);
        profile::begin_tick(200, profile::Mode::SpaceBattle);
        t200_started.store(true, std::memory_order_release);
        while (!t200_release.load(std::memory_order_acquire)) std::this_thread::yield();
        profile::add_zone_ns(z_sim, 9'000'000);
        profile::end_tick();
    });
    while (!t200_started.load(std::memory_order_acquire)) std::this_thread::yield();

    ov.begin_capture(20.0);
    t200_release.store(true, std::memory_order_release);
    sim_early.join();

    // Run two completed ticks bracketed by host frames on the common profile::now_ns() monotonic clock.
    for (uint64_t idx = 0; idx < 2; ++idx) {
        const uint64_t tick_id = 201 + idx;
        const int64_t f_start = profile::now_ns();
        profile::begin_tick(tick_id, profile::Mode::SpaceBattle);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        profile::add_zone_ns(z_sim, static_cast<int64_t>((idx + 1) * 1'500'000));
        profile::end_tick();
        const int64_t f_end = profile::now_ns();
        FrameTimes ft = make_frame(500 + idx, profile::Mode::SpaceBattle,
                                   static_cast<float>(f_end - f_start) / 1e6f, f_start);
        ft.sim_tick = tick_id;
        ft.end_ns = f_end;
        ov.add_frame(ft);
    }

    // Start tick 203 and stop Shift+F11 mid-tick -> tick 203 must not appear as a partial/torn record.
    std::atomic<bool> t203_started{false};
    std::atomic<bool> t203_release{false};
    std::thread sim_late([&] {
        const profile::WorkloadScope sim_scope(profile::Workload::Simulation);
        profile::begin_tick(203, profile::Mode::SpaceBattle);
        profile::add_zone_ns(z_sim, 4'000'000);
        t203_started.store(true, std::memory_order_release);
        while (!t203_release.load(std::memory_order_acquire)) std::this_thread::yield();
        profile::end_tick();
    });
    while (!t203_started.load(std::memory_order_acquire)) std::this_thread::yield();

    const FrameOverlay::CaptureData cap = ov.end_capture(22.0, false);
    t203_release.store(true, std::memory_order_release);
    sim_late.join();

    CHECK(!ov.capturing());
    CHECK(!profile::enabled());
    CHECK(cap.frames.size() == 2);
    CHECK(cap.ticks.size() == 2);
    CHECK(cap.ticks[0].frame == 201 && cap.ticks[1].frame == 202);
    for (size_t i = 0; i < 2; ++i) {
        CHECK(cap.frames[i].sim_tick == cap.ticks[i].frame);
        CHECK(cap.frames[i].start_ns > 0 && cap.frames[i].end_ns >= cap.frames[i].start_ns);
        CHECK(cap.ticks[i].start_ns >= static_cast<uint64_t>(cap.frames[i].start_ns));
        CHECK(cap.ticks[i].end_ns >= cap.ticks[i].start_ns);
        CHECK(cap.ticks[i].end_ns <= static_cast<uint64_t>(cap.frames[i].end_ns));
    }

    const std::string trace = FrameOverlay::format_chrome_trace(cap.frames, cap.gpu, cap.ticks);
    CHECK(trace.find("\"sim_tick\":201") != std::string::npos);
    CHECK(trace.find("\"sim_tick\":202") != std::string::npos);
    CHECK(trace.find("\"frame\":201,\"start_ns\":" + std::to_string(cap.ticks[0].start_ns) +
                     ",\"end_ns\":" + std::to_string(cap.ticks[0].end_ns)) != std::string::npos);
    CHECK(trace.find("\"frame\":202,\"start_ns\":" + std::to_string(cap.ticks[1].start_ns) +
                     ",\"end_ns\":" + std::to_string(cap.ticks[1].end_ns)) != std::string::npos);
}

bool near(double a, double b, double tolerance = 0.01) { return std::fabs(a - b) <= tolerance; }

void test_fps_figures() {
    using profile::Mode;
    FrameWindow w;
    CHECK(w.stats().frames == 0 && w.stats().average == 0.0);
    // A load: nothing counts until a frame has settled, and that frame (it may hold the end of the load) does not either.
    w.add(900.0, Mode::SpaceBattle, false, false);
    w.add(400.0, Mode::SpaceBattle, false, true);
    CHECK(w.stats().frames == 0);
    for (int i = 0; i < 199; ++i) w.add(10.0, Mode::SpaceBattle, false, true);
    w.add(50.0, Mode::SpaceBattle, false, false);  // streaming during play counts
    FpsStats s = w.stats();
    CHECK(s.frames == 200 && near(s.seconds, 2.04));
    CHECK(near(s.average, 200.0 / 2.04) && near(s.min, 20.0) && near(s.max, 100.0));
    CHECK(near(s.low1, 100.0));             // one slow frame in 200 is above the 99th percentile
    CHECK(near(s.current, 46.0 / 0.5));     // the last 0.5 s: 45 frames of 10 ms and the 50 ms one
    w.add(40.0, Mode::SpaceBattle, false, true);
    w.add(40.0, Mode::SpaceBattle, false, true);
    CHECK(near(w.stats().low1, 25.0));      // three in 202

    // A mode change restarts the figures.
    w.add(5.0, Mode::Galactic, false, true);
    CHECK(w.stats().frames == 0);
    w.add(20.0, Mode::Galactic, false, true);
    s = w.stats();
    CHECK(s.frames == 1 && near(s.current, 50.0) && near(s.average, 50.0) && near(s.min, 50.0) && near(s.max, 50.0) && near(s.low1, 50.0));

    // So does a load within the mode (a save loaded from the map): neither it nor the streaming after it counts.
    w.add(3000.0, Mode::Galactic, true, true);
    CHECK(w.stats().frames == 0 && !w.counting());
    w.add(200.0, Mode::Galactic, false, false);
    w.add(20.0, Mode::Galactic, false, true);
    CHECK(w.stats().frames == 0 && w.counting());
    w.add(20.0, Mode::Galactic, false, true);
    CHECK(w.stats().frames == 1 && near(w.stats().min, 50.0));

    // The window: a frame leaves it kWindowMs after it ended.
    w.add(100.0, Mode::Galactic, false, true);
    for (int i = 0; i < 999; ++i) w.add(10.0, Mode::Galactic, false, true);
    CHECK(near(w.stats().min, 10.0));
    w.add(10.0, Mode::Galactic, false, true);
    s = w.stats();
    CHECK(near(s.min, 100.0) && s.frames == 1000 && near(s.seconds, 10.0));
}

void test_frame_time_graph() {
    using profile::Mode;
    FrameWindow w;
    CHECK(w.graph(100) == std::vector<float>(100, 0.0f) && w.graph(0).empty());
    // 100 ms a column. A stall covers every column it lasted through; a short spike keeps its height.
    w.add(350.0, Mode::Menu, false, false);
    for (int i = 0; i < 20; ++i) w.add(10.0, Mode::Menu, false, true);
    w.add(33.0, Mode::Menu, false, true);
    std::vector<float> g = w.graph(100);
    CHECK(g.size() == 100 && g[99] == 33.0f && g[98] == 10.0f && g[97] == 350.0f && g[94] == 350.0f && g[93] == 0.0f);
    // Columns stay put as time passes: one column later the graph is the same, one step to the left.
    for (int i = 0; i < 10; ++i) w.add(10.0, Mode::Menu, false, true);
    const std::vector<float> later = w.graph(100);
    CHECK(std::equal(g.begin() + 1, g.end(), later.begin()) && later[99] == 10.0f);
}

void test_overlay_places() {
    using namespace alamo::game;
    // Six different places, back to the first; each name reads back.
    OverlayAnchor a = OverlayAnchor::TopRight;
    for (const OverlayAnchor want : kOverlayAnchors) {
        CHECK(a == want && parse_overlay_anchor(overlay_anchor_name(a)) == a);
        a = next_overlay_anchor(a);
    }
    CHECK(a == OverlayAnchor::TopRight && !parse_overlay_anchor("middle"));

    const auto is = [](const PixelRect& r, float x0, float y0, float x1, float y1) {
        return r.x0 == x0 && r.y0 == y0 && r.x1 == x1 && r.y1 == y1;
    };
    CHECK(is(place_overlay(OverlayAnchor::TopRight, 1920, 1080, 400, 300), 1512, 8, 1912, 308));
    CHECK(is(place_overlay(OverlayAnchor::BottomCentre, 1920, 1080, 400, 300), 760, 772, 1160, 1072));
    CHECK(is(place_overlay(OverlayAnchor::BottomLeft, 1920, 1080, 400, 300), 8, 772, 408, 1072));
    // Clear of the boxes at its own edge and in its own columns only.
    const std::vector<PixelRect> hud = {{0, 900, 300, 1080}, {250, 880, 500, 1080}, {1000, 700, 1900, 1080}, {0, 0, 200, 40}};
    CHECK(is(place_overlay(OverlayAnchor::BottomLeft, 1920, 1080, 400, 300, hud), 8, 572, 408, 872));
    CHECK(is(place_overlay(OverlayAnchor::TopLeft, 1920, 1080, 400, 300, hud), 8, 48, 408, 348));
    CHECK(is(place_overlay(OverlayAnchor::TopRight, 1920, 1080, 400, 300, hud), 1512, 8, 1912, 308));
    // Inside the view first, however little room the HUD or the window leaves.
    CHECK(is(place_overlay(OverlayAnchor::BottomRight, 1920, 1080, 400, 800, hud), 1512, 0, 1912, 800));
    CHECK(is(place_overlay(OverlayAnchor::BottomRight, 320, 200, 400, 300), 0, 0, 400, 300));
}

// Everything the overlay draws, in pixels.
PixelRect drawn(const FrameOverlay& ov, uint32_t w, uint32_t h) {
    const auto raster = ui::make_box_rasterizer();
    ui::FontCache fonts{*raster};
    const ui::HudCanvas canvas = ui::HudCanvas::make(w, h, 1.0f);
    ui::HudDrawList dl;
    ov.build(dl, canvas, fonts, 1.0);
    PixelRect box{1e9f, 1e9f, -1e9f, -1e9f};
    for (const ui::HudList list : {ui::HudList::Alpha, ui::HudList::Text})
        for (const ui::HudQuad& q : dl.items(ui::kHudLayers - 1, list)) {
            const ui::Vec2f a = canvas.canvas_to_pixel(q.min.x, q.max.y), b = canvas.canvas_to_pixel(q.max.x, q.min.y);
            box = {std::min(box.x0, a.x), std::min(box.y0, a.y), std::max(box.x1, b.x), std::max(box.y1, b.y)};
        }
    return box;
}

void test_panel_stays_in_the_window() {
    FrameOverlay ov;
    for (uint32_t i = 0; i < 300; ++i) ov.add_frame(make_frame(i, profile::Mode::SpaceBattle, i % 50 ? 7.0f : 60.0f, 0));
    for (const bool shown : {true, false}) {  // the panel, then the toast on its own
        ov.set_shown(shown, false);
        ov.set_status("F11 overlay: moved", 2.0);
        for (const auto& [w, h] : {std::pair{800u, 600u}, {1280u, 720u}, {1920u, 1080u}, {2560u, 1440u}, {3440u, 1440u}, {3840u, 2160u}})
            for (const OverlayAnchor a : alamo::game::kOverlayAnchors) {
                ov.set_anchor(a);
                const PixelRect r = drawn(ov, w, h);
                const float fw = static_cast<float>(w), fh = static_cast<float>(h);
                const bool top = a == OverlayAnchor::TopRight || a == OverlayAnchor::TopLeft || a == OverlayAnchor::TopCentre;
                const bool ok = r.x0 >= 0.0f && r.y0 >= 0.0f && r.x1 <= fw && r.y1 <= fh && r.x1 > r.x0 &&
                                near(top ? r.y0 : fh - r.y1, 8.0, 0.1);
                if (!ok) std::printf("  %ux%u %s: %.1f,%.1f .. %.1f,%.1f\n", w, h, alamo::game::overlay_anchor_name(a), r.x0, r.y0, r.x1, r.y1);
                CHECK(ok);
            }
    }
}

void test_capture_filters_pre_capture_gpu_slots() {
    profile::stop();
    FrameOverlay ov;
    ov.set_log(true);
    ov.set_gpu_init(true, 2);

    const int64_t t0 = 50'000'000'000ll;
    // Frame 10 was submitted before capture began (still in flight in slot 0).
    FrameTimes pre = make_frame(10, profile::Mode::SpaceBattle, 14.0f, t0);
    ov.mark_gpu_slot(0, pre.frame_index, pre.start_ns, pre.mode);
    ov.add_frame(pre);

    // Capture starts at frame 11.
    ov.begin_capture(30.0, 11);

    // Slot 0 (frame 10) completes during capture: must NOT enter capture_gpu_, but still patches recent/logged frame 10.
    ov.record_gpu_slot(0, {{"frame", 5.5f}, {"scene", 3.2f}});

    // Frame 11 runs during capture in slot 1.
    FrameTimes in_cap = make_frame(11, profile::Mode::SpaceBattle, 16.0f, t0 + 16'000'000ll);
    ov.mark_gpu_slot(1, in_cap.frame_index, in_cap.start_ns, in_cap.mode);
    ov.add_frame(in_cap);
    ov.record_gpu_slot(1, {{"frame", 6.25f}, {"scene", 4.0f}});

    const FrameOverlay::CaptureData cap = ov.end_capture(31.0, false);
    CHECK(cap.frames.size() == 1 && cap.frames[0].frame_index == 11);
    CHECK(cap.gpu.size() == 1 && cap.gpu[0].frame_index == 11);
    CHECK(cap.frames[0].gpu_frame > 6.2f && cap.frames[0].gpu_frame < 6.3f);
    // Pre-capture frame 10 was still patched in logged_frames_ and recent_frames_.
    CHECK(ov.logged_frames().size() == 2);
    CHECK(ov.logged_frames()[0].gpu_frame > 5.4f && ov.logged_frames()[0].gpu_frame < 5.6f);
    CHECK(ov.recent_frames().size() == 2);
    CHECK(ov.recent_frames()[0].gpu_frame > 5.4f && ov.recent_frames()[0].gpu_frame < 5.6f);
    CHECK(ov.logged_gpu().size() == 2);
}

void test_cpu_subphases_and_nested_world_render_spans() {
    const int64_t t0 = 80'000'000'000ll;
    FrameTimes f = make_frame(77, profile::Mode::LandBattle, 35.0f, t0);
    f.story = 1.4f;
    f.record_acquires = 0.7f;
    f.ui_upload = 0.9f;
    f.gui_build = 2.6f;
    f.submit = 1.1f;
    f.world_render = 12.0f;
    f.render_cull = 1.5f;
    f.render_sort = 1.2f;
    f.render_fill = 2.3f;
    f.render_record = 4.1f;
    f.render_post = 1.8f;
    f.render = f.pre_frame + f.wait_acquire + f.record_acquires + f.ui_upload + f.prepare + f.world_render + f.hud_feed +
               f.hud_build + f.gui_build + f.hud_record + f.submit + f.wait_present;
    f.frame = f.input + f.sim + f.story + f.render + f.audio + 1.0f;
    f.end_ns = t0 + static_cast<int64_t>(f.frame * 1'000'000.0f);

    const std::string rep = FrameOverlay::format_frame_report({f}, {}, 33.33, 5);
    CHECK(rep.find("story") != std::string::npos);
    CHECK(rep.find("record_acquires") != std::string::npos);
    CHECK(rep.find("ui_upload") != std::string::npos);
    CHECK(rep.find("gui_build") != std::string::npos);
    CHECK(rep.find("submit") != std::string::npos);
    CHECK(rep.find("wr.cull") != std::string::npos);
    CHECK(rep.find("wr.sort") != std::string::npos);
    CHECK(rep.find("wr.fill") != std::string::npos);
    CHECK(rep.find("wr.record") != std::string::npos);
    CHECK(rep.find("wr.post") != std::string::npos);

    const std::string trace = FrameOverlay::format_chrome_trace({f}, {}, {});
    const size_t sim_pos = trace.find("\"name\":\"sim\"");
    const size_t story_pos = trace.find("\"name\":\"story\"");
    const size_t ren_pos = trace.find("\"name\":\"render\"");
    CHECK(sim_pos != std::string::npos && story_pos != std::string::npos && ren_pos != std::string::npos);
    CHECK(sim_pos < story_pos && story_pos < ren_pos);
    CHECK(trace.find("\"name\":\"record_acquires\"") != std::string::npos);
    CHECK(trace.find("\"name\":\"ui_upload\"") != std::string::npos);
    CHECK(trace.find("\"name\":\"gui_build\"") != std::string::npos);
    CHECK(trace.find("\"name\":\"submit\"") != std::string::npos);
    CHECK(trace.find("\"name\":\"wr.cull\"") != std::string::npos);
    CHECK(trace.find("\"name\":\"wr.sort\"") != std::string::npos);
    CHECK(trace.find("\"name\":\"wr.fill\"") != std::string::npos);
    CHECK(trace.find("\"name\":\"wr.record\"") != std::string::npos);
    CHECK(trace.find("\"name\":\"wr.post\"") != std::string::npos);
}

void test_frame_window_stats_caching() {
    using profile::Mode;
    FrameWindow w;
    // Repeated calls before any settled frames return exact zeros.
    const FpsStats s0a = w.stats();
    const FpsStats s0b = w.stats();
    CHECK(s0a.frames == 0 && s0b.frames == 0 && s0b.average == 0.0);

    w.add(10.0, Mode::SpaceBattle, false, true);  // settles
    CHECK(w.stats().frames == 0 && w.stats().frames == 0);

    w.add(20.0, Mode::SpaceBattle, false, true);
    const FpsStats s1a = w.stats();
    const FpsStats s1b = w.stats();
    CHECK(s1a.frames == 1 && s1b.frames == 1);
    CHECK(near(s1a.average, 50.0) && near(s1b.average, 50.0));
    CHECK(near(s1a.min, 50.0) && near(s1b.min, 50.0));

    // Next add invalidates cache immediately.
    w.add(10.0, Mode::SpaceBattle, false, true);
    const FpsStats s2a = w.stats();
    const FpsStats s2b = w.stats();
    CHECK(s2a.frames == 2 && s2b.frames == 2);
    CHECK(near(s2a.average, 2000.0 / 30.0) && near(s2b.average, 2000.0 / 30.0));
    CHECK(near(s2a.min, 50.0) && near(s2a.max, 100.0));
    CHECK(near(s2b.min, 50.0) && near(s2b.max, 100.0));
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_frame_overlay_tests") {
    test_fps_figures();
    test_frame_window_stats_caching();
    test_frame_time_graph();
    test_overlay_places();
    test_panel_stays_in_the_window();
    test_per_mode_report_and_hitches();
    test_live_capture_and_chrome_trace();
    test_capture_filters_pre_capture_gpu_slots();
    test_cpu_subphases_and_nested_world_render_spans();
    test_f11_completed_records_and_delayed_tick();
    test_shift_f11_mid_tick_toggle_and_clock_correlation();
    if (g_fail) {
        std::printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("frame overlay tests OK\n");
    return 0;
}
