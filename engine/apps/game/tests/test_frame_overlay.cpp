// alamo_game_frame_overlay_tests: per-mode frame/GPU reporting, worst-frame hitch context,
// Shift+F11 live capture windowing, GPU slot patching, and Chrome Trace / Perfetto JSON export.
#include <cstdio>
#include <string>
#include <vector>

#include "../app/frame_overlay.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/test/support.hpp"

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
    ov.record_gpu_slot(0, {{"frame", 7.5f}, {"scene", 5.2f}, {"hud", 0.6f}});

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

}  // namespace

int main() {
    test_per_mode_report_and_hitches();
    test_live_capture_and_chrome_trace();
    if (g_fail) {
        std::printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("frame overlay tests OK\n");
    return 0;
}
