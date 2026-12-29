// alamo_game App: bm2 rendered benchmark runs (benchmark_scenario.hpp has the file side).
//
//   --bench-scenario S.abench   the scenario's save loads with its recorded orders as the session's replay (the run's own
//                               commands, e.g. the autopilot's battle choice, are ignored by the pipeline: the stream has
//                               them at the same ticks); at the end the run's CRC log is checked against the fingerprint
//                               ("scenario changed, not comparable", exit 3, when it differs).
//   --bench-make S.abench       a normal benchmark run from --bench-save; when it passed (presentation check included) the
//                               save, the run's recorded commands and its CRC log are written as the scenario S.
//   Camera (format-2 `camera` keys): from the first gameplay frame of the run on (warm-up included, so the settle covers
//   the path's first view) the drawn world view's camera is replaced by camera_pose(keys, camera_time(ticks run, alpha)):
//   a function of the measured tick count and the frame's render alpha only, never of wall-clock time. The path drives
//   the view (galactic or battle) shown at that first frame; the other view keeps its own camera. camera_anchor start
//   adds that view's own camera target at that frame to every key's target.
//   GPU timers (t06): a GpuTimer over every frame ("frame" around the whole command buffer, the renderer's own scopes
//   inside, listed at BenchReport::gpu_ms in benchmark.hpp); a slot's results are read when the slot comes round again
//   (FrameRing guarantees that frame finished) and kept only when that frame counted; the last frames are read after a wait_idle.
#include "game_app.hpp"
#include "bench_threaded.hpp"

namespace alamo_game_app {

bool App::bench_scenario_start() {
    auto& scenario = driver_.scenario;
    const sim::bench::Scenario* sc = opt_.bench.scenario_data.get();
    if (sc && !opt_.bench.make && sc->orders.present()) {
        std::string err;
        if (!commands::CommandRecording::load(sc->resolve(sc->orders), scenario.orders, &err)) {
            bench_fail("the scenario's orders: " + err);
            return false;
        }
        scenario.have_orders = true;
    }
    if (sc)
        std::printf("benchmark: scenario %s version %u (%s, %zu camera keys%s)%s\n", sc->name.c_str(), sc->version,
                    opt_.bench.make ? "make" : "run", sc->camera.size(), sc->camera_anchor == sim::bench::CameraAnchor::Start ? ", anchor start" : "",
                    scenario.have_orders ? ", replaying its orders" : "");
    scenario.gpu_on = gpu_.timer.init(ctx_, gpu_.ring.frames_in_flight(), 512);
    scenario.slot_counted.assign(gpu_.ring.frames_in_flight(), 0);
    if (bench_live_battle()) {
        tools_.overlay.set_log(true);
        tools_.overlay.set_gpu_init(scenario.gpu_on, gpu_.ring.frames_in_flight());
    }
    if (!scenario.gpu_on) std::printf("benchmark: no GPU timestamps on this queue (no GPU timer scopes)\n");
    return true;
}

bool App::bench_camera(ui::CameraParams& cp, int view, uint32_t w, uint32_t h) {
    auto& scenario = driver_.scenario;
    const sim::bench::Scenario* sc = opt_.bench.scenario_data.get();
    auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay);
    if (!bench_active() || !sc || sc->camera.empty() || (!session_ && !tb) || driver_.bench.phase == BenchState::Phase::Loading) return false;
    if (scenario.view == 0) {  // the first gameplay frame: this view is the path's
        scenario.view = view;
        scenario.anchor = cp.target;
    }
    if (view != scenario.view) return false;
    const auto live_frame = [&]() {
        const uint64_t cur_frame = tb ? tb->current_frame() : session_->host().frame();
        return cur_frame;
    };
    const uint64_t cur_frame = (view == 2 && bview_.active() && !tb) ? published_battle_tick() : live_frame();
    const uint64_t ran = (bench_measuring() || bench_done()) && cur_frame >= driver_.bench.start_tick ? cur_frame - driver_.bench.start_tick : 0;
    const float alpha = bench_fixed() ? bench_alpha() : render_alpha();
    double cam_t = sim::bench::camera_time(ran, alpha);
    if (tb && opt_.bench_hold_tick > 0 && bench_measuring() && driver_.bench.t_start != Clock::time_point{}) {
        // #1910 (11a): during held-tick responsiveness test, advance camera smoothly on wall clock so it keeps moving
        // across every rendered frame while the simulation tick is held.
        cam_t = ms_since(driver_.bench.t_start) * 30.0 / 1000.0;
    }
    const sim::bench::CameraKey p = sim::bench::camera_pose(sc->camera, cam_t);
    ui::Vec3 t{p.target[0], p.target[1], p.target[2]};
    if (sc->camera_anchor == sim::bench::CameraAnchor::Start) t = t + scenario.anchor;
    const float yaw = p.yaw_deg * ui::kDegToRad, pitch = p.pitch_deg * ui::kDegToRad;
    const ui::Vec3 dir{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    cp.target = t;
    cp.eye = t + dir * p.distance;
    cp.up = {0, 0, 1};
    cp.roll = 0.0f;
    cp.orbit_yaw = yaw;
    cp.orbit_pitch = pitch;
    cp.distance = p.distance;
    if (p.fov_deg > 0.0f)
        cp.fov_x = view == 2 && h ? ui::tactical_fov_x(p.fov_deg, static_cast<float>(w) / static_cast<float>(h)) : p.fov_deg * ui::kDegToRad;
    if (tb && opt_.bench_hold_tick > 0 && bench_measuring() && tb->owner().is_holding_tick()) {
        tb->record_held_camera(ft_.frame_index, cp.eye.x, cp.eye.y, cp.eye.z);
    }
    return true;
}

void App::bench_collect_scopes(uint32_t slot) {
    auto& scenario = driver_.scenario;
    ++scenario.gpu_frames;
    for (const rhi::GpuTimerResult& res : gpu_.timer.results()) {
        if (bench_live_battle() && res.name == "frame")
            tools_.overlay.record_gpu_slot(slot, {{res.name, static_cast<float>(res.ms)}});
        auto it = std::find_if(scenario.gpu_ms.begin(), scenario.gpu_ms.end(), [&](const auto& e) { return e.first == res.name; });
        if (it == scenario.gpu_ms.end()) it = scenario.gpu_ms.insert(scenario.gpu_ms.end(), {res.name, {}});
        it->second.push_back(static_cast<float>(res.ms));
    }
}

void App::bench_gpu_begin(rhi::Frame& f, VkCommandBuffer cmd) {
    auto& scenario = driver_.scenario;
    scenario.gpu_slot = UINT32_MAX;
    scenario.gpu_frame_scope = UINT32_MAX;
    if (!scenario.gpu_on) return;
    const uint32_t slot = f.slot();
    gpu_.timer.begin_frame(cmd, slot);  // reads the slot's last use (finished: FrameRing handed the slot out again)
    if (slot < scenario.slot_counted.size() && scenario.slot_counted[slot]) {
        bench_collect_scopes(slot);
    }
    if (slot < scenario.slot_counted.size()) scenario.slot_counted[slot] = 0;
    scenario.gpu_slot = slot;
    scenario.gpu_frame_scope = gpu_.timer.begin_scope(cmd, "frame");
}

void App::bench_gpu_end(VkCommandBuffer cmd) {
    auto& scenario = driver_.scenario;
    if (scenario.gpu_on && scenario.gpu_frame_scope != UINT32_MAX) gpu_.timer.end_scope(cmd, scenario.gpu_frame_scope);
    scenario.gpu_frame_scope = UINT32_MAX;
}

void App::bench_gpu_counted(bool counted) {
    auto& scenario = driver_.scenario;
    if (scenario.gpu_slot < scenario.slot_counted.size()) {
        scenario.slot_counted[scenario.gpu_slot] = counted ? 1 : 0;
        if (counted && bench_live_battle())
            tools_.overlay.mark_gpu_slot(scenario.gpu_slot, ft_.frame_index, ft_.start_ns, current_profile_mode());
    }
    scenario.gpu_slot = UINT32_MAX;
}

void App::bench_scenario_end(BenchReport& r) {
    auto& scenario = driver_.scenario;
    BenchState& b = driver_.bench;
    // GPU timers: the frames still in flight, then the stats per scope.
    if (scenario.gpu_on) {
        gpu_.ring.wait_idle();
        for (uint32_t slot = 0; slot < scenario.slot_counted.size(); ++slot) {
            if (!scenario.slot_counted[slot] || !gpu_.timer.collect(slot)) continue;
            bench_collect_scopes(slot);
        }
        gpu_.timer.shutdown();
        scenario.gpu_on = false;
        r.gpu_timestamps = true;
    }
    r.gpu_frames = scenario.gpu_frames;
    for (const auto& [name, ms] : scenario.gpu_ms) r.gpu_ms.emplace_back(name, frame_time_stats(ms));
    const sim::bench::Scenario* sc = opt_.bench.scenario_data.get();
    if (!sc) return;
    r.scenario = opt_.bench.scenario;
    r.scenario_version = sc->version;
    r.camera_keys = sc->camera.size();
    auto* tb = threaded_bench_ptr(b.threaded_replay);
    if ((!session_ && !tb) || b.failed) return;
    if (sc->is_live_battle() && !opt_.bench.report.empty() && !bench_write_samples()) {
        b.failed = true;
        b.error = std::string("cannot write ") + bench_live_label() + " samples";
        return;
    }
    const CrcLog& crc_log = tb ? tb->owner().crc_log() : session_->host().crc_log();
    if (!opt_.bench.make) {  // the fingerprint: the same work as the run that made the scenario
        if (b.start_tick != sc->start_tick) {
            r.fingerprint = "the run started at tick " + std::to_string(b.start_tick) + ", the scenario at " + std::to_string(sc->start_tick);
        } else {
            const std::string why = check_bench_fingerprint(*sc, crc_log, r.end_tick);
            r.fingerprint = why.empty() ? "match" : why;
        }
        if (r.fingerprint != "match") {
            scenario.not_comparable = true;
            b.failed = true;
            b.error = "scenario changed, not comparable: " + r.fingerprint;
            std::printf("benchmark: %s\n", b.error.c_str());
        }
        return;
    }
    // --bench-make: only a run whose recorded orders replay to the same CRC log (the presentation check) becomes a scenario.
    if (r.presentation_check != "match") {
        b.failed = true;
        b.error = "--bench-make: the presentation check did not match, no scenario written";
        return;
    }
    const uint64_t save_tick = session_->load_point().tick;
    if (b.start_tick != save_tick) {
        b.failed = true;
        b.error = "--bench-make: the measurement started at tick " + std::to_string(b.start_tick) + ", not at the save's tick " +
                  std::to_string(save_tick);
        return;
    }
    std::string summary, err;
    const sim::bench::Scenario* base = sc->name.empty() ? nullptr : sc;
    if (!write_game_scenario(opt_.bench.scenario, base, opt_.bench.save, recording_, session_->host().crc_log(), save_tick, r.ticks,
                             opt_.bench, &summary, &err)) {
        b.failed = true;
        b.error = "--bench-make: " + err;
        return;
    }
    r.scenario_made = opt_.bench.scenario;
    std::printf("bench-make: %s\n", summary.c_str());
}

}  // namespace alamo_game_app
