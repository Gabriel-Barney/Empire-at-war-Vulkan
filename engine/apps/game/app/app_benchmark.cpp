// alamo_game App: BM2a benchmark mode (benchmark.hpp has the options, presets, fixed-frames clock, statistics and report).
//
//   alamo_game --benchmark realtime|fixed --bench-save FILE [--bench-preset NAME] [--bench-ticks N] [...]
//
// The run starts straight from the save (no intro, menus or attract demo), takes no player input (the idle frame: cursor
// parked, not inside the window), draws no cursor, tooltips, hover or frame-time overlay, plays no movies and reads no
// video options file: the preset sets the window size, present mode, frame cap and video options (a real-time run's command
// line wins for the present mode and cap). What would wait for the player is answered at once, in the frame it appears (so
// the same tick in every run): the battle prompt = Begin (the battle is fought and drawn), the battle load screen = Begin,
// the battle-end screen = Continue, a story dialog = closed, a full-screen movie = finished (STORY_MOVIE_DONE sent), an
// advisor loop = stopped, a story summary = closed; a saved pause is lifted; a retry box (mission lost) fails the run.
// Sim-facing presentation timing is tied to ticks: the audio clock advances 1/30 s per tick (a speech's STORY_SPEECH_DONE),
// and every story UI notification raised between two ticks is sent just before the next one (bench_step_sim).
//   Phases: Loading (the save loads, its load screen) -> Settling (gameplay frames, the sim holds until settle_frames
//   settled frames in a row) -> Measuring (the measured ticks) -> Done. Real-time: the original pacing
//   (GameSession::loop_iteration, 30 ticks/s on the wall clock), every gameplay frame measured. Fixed frames: one tick per
//   K counted frames, the presentation clock on the counted frames, alpha (sub + 1) / K, blocking models; a frame counts
//   only when present_settled(), else it is drawn again. Frames outside gameplay (load screens, dialogs holding the sim)
//   are excluded in both modes. TAA (BM2b): the preset's in both modes. In fixed frames the TAA history restarts with the
//   measurement and every measured frame is drawn TAA-provisional: one that counts is kept, any other (unsettled,
//   excluded, a forced --bench-redraw-every redraw) is taken back (Renderer::discard_taa_frame), so the history and the
//   jitter cycle only ever see counted frames.
//   At the end: the report (stdout and --bench-report), the CRC log (--bench-crc-out) and, unless --bench-no-verify, the
//   presentation on/off check (crc_check: the save replayed with the run's recorded commands gives the same CRC log).
#include <chrono>
#include <filesystem>
#include <map>
#include <sstream>
#include <thread>

#include "game_app.hpp"
#include "present_latency.hpp"
#include "bench_threaded.hpp"
#include <cmath>
#include "alamo/core/bytes.hpp"  // write_text_file
#include "alamo/sim/battle_ai.hpp"

namespace alamo_game_app {

namespace {
constexpr double kSettleLimitMs = 300000.0;  // the warm-up gives up after 5 minutes
constexpr double kStallLimitMs = 60000.0;    // no measured frame for a minute while measuring: stalled
}  // namespace

void App::bench_apply_window() {
    const BenchPreset& p = *find_bench_preset(opt_.bench.preset);  // checked in main (check_benchmark_options)
    if (!opt_.size_set) {
        opt_.width = p.width;
        opt_.height = p.height;
    }
    // Fixed frames: V-sync off and no cap, whatever the preset or the command line says (t03); real-time: the command
    // line's (--vsync / --mailbox / --immediate, --frame-cap), else the preset's.
    if (bench_fixed() || !opt_.mode_set)
        opt_.mode = bench_fixed() || !p.vsync ? rhi::PresentMode::Immediate : rhi::PresentMode::Fifo;
    if (bench_fixed() || !opt_.frame_cap_set) opt_.frame_cap = bench_fixed() ? 0 : p.frame_cap;
    opt_.mode_set = opt_.frame_cap_set = true;
    opt_.audio = p.audio == BenchAudio::Off ? AudioBackendKind::Off : AudioBackendKind::Null;
}

static_assert(ui::kAaOff == 0 && ui::kAaTaa == 2, "benchmark.cpp's anti-aliasing modes");

void App::bench_apply_video() {
    const BenchPreset& p = *find_bench_preset(opt_.bench.preset);
    VideoProfile v;
    v.vsync = opt_.mode != rhi::PresentMode::Immediate;
    v.frame_cap = opt_.frame_cap;
    v.detail = p.detail;
    v.anti_alias = p.anti_alias;  // fixed frames too: redrawn frames are discarded from the TAA history (BM2b)
    v.gamma = p.gamma;
    ui::set_advanced_detail(v.advanced, p.detail);
    v.advanced.soft_shadows = p.soft_shadows;
    v.advanced.heat_distortion = p.heat_distortion;
    v.advanced.bloom = p.bloom;
    v.advanced.ambient_occlusion = p.ambient_occlusion;
    v.advanced.anisotropy = p.anisotropy;
    display_.profile = v;
    display_.detail_options = true;
    std::printf("benchmark: preset %s (%s)\n", std::string(p.name).c_str(), std::string(p.description).c_str());
}

bool App::bench_start() {
    driver_.bench.t_load = Clock::now();
    std::printf("benchmark: %s mode, %" PRIu64 " ticks%s, save %s, window %ux%u\n", bench_mode_name(opt_.bench.mode), opt_.bench.ticks,
                bench_fixed() ? (", " + std::to_string(opt_.bench.frames_per_tick) + " frames per tick").c_str() : "",
                opt_.bench.save.c_str(), win_.width(), win_.height());
    if (!opt_.bench.png_dir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(host_path(opt_.bench.png_dir), ec);  // #137: UTF-8; a failure shows as FAILED PNG writes
    }
    if (!bench_scenario_start()) return true;  // the scenario's orders and the GPU timer (a failure is in the report)
    ui_.bench_rt.reset();
    if (bench_dedicated()) {
        session_ui_.battle.audio_stream = std::make_unique<OrderedBattleAudioStream>(512);
        session_ui_.battle.audio_cursor.reset();
        session_ui_.battle.notice_stream = std::make_unique<OrderedBattleNoticeStream>(512);
        session_ui_.battle.notice_cursor.reset();
        battle_overlays_.reset(data_);
        auto tb = std::make_shared<ThreadedBenchReplay>();
        ThreadedBenchConfig tcfg;
        tcfg.data = &data_;
        tcfg.sim_js = js_.get();
        tcfg.save_path = opt_.bench.save;
        tcfg.story_text = ui_.story_text_lookup();
        tcfg.replay = bench_replay();
        recording_ = {};
        tcfg.record = &recording_;
        tcfg.hud_consts = &hud_consts_;
#ifdef ALAMO_GAME_HAVE_CONTROLS
        tcfg.hud_types = ui_.hud_types;
#endif
        tcfg.crc_cadence = opt_.crc_every;
        tcfg.max_ticks = opt_.bench.ticks;
        tcfg.hold_tick = opt_.bench_hold_tick;
        tcfg.hold_ms = opt_.bench_hold_ms;
        tcfg.reduced = opt_.bench_reduced;
        tcfg.land = bench_live_land();
        tcfg.ai_lane = opt_.ai_lane;
        tcfg.profile = opt_.profile;
        tcfg.show_path_lines = menu_.options.camera.show_path_lines;
        tcfg.record_event_log = !opt_.bench_ctrl.event_log.empty();
        tcfg.shot_z_adjust = [this](objects::TypeIndex type) { return shot_z_adjust(type); };
        tcfg.audio_rules = audio_.battle_rules();
        tcfg.audio_stream = session_ui_.battle.audio_stream.get();
        tcfg.notice_stream = session_ui_.battle.notice_stream.get();
        std::string err;
        if (!tb->start(tcfg, &err)) {
            driver_.scenario.not_comparable = opt_.bench.scenario_data && !opt_.bench.make;
            bench_fail(err.empty() ? "dedicated simulation owner startup failed" : err);
            return true;
        }
        if (opt_.profile) {
            profile::register_zone("tac.ai.capture");
            profile::register_zone("tac.ai.collect");
        }
        js_->report_workers(gpu_.render_pool ? "simulation" : "shared");
        if (gpu_.render_pool) gpu_.render_pool->report_workers("render");
        const uint32_t render_workers = gpu_.render_pool ? gpu_.render_pool->worker_count() : 0;
        std::printf("%s: seed %u, %s, parallel combat on, amortization on, lane %s, "
                    "workers %u, background %u, crc every %u, profile %d\n",
                    bench_live_label(), tb->seed(), bench_live_land() ? "land AI 1" : "AI 1+2, steering on",
                    tb->ai_lane() ? "on" : "off", js_->worker_count() + render_workers,
                    gpu_.js->background_worker_count(), tb->crc_cadence(), opt_.profile);
        if (!bview_.start_from_info(gpu_, data_, tb->start_info(), targets_.width, targets_.height, &err, {},
                                    ui_.hud_types, &hud_consts_)) {
            tb->owner().join();
            bench_fail("dedicated BattleView start failed: " + err);
            return true;
        }
        if (!bview_.space()) build_radar_terrain();
        if (!opt_.bench_reduced) {
            preload_battle_assets();
            const auto& si = tb->start_info();
            ui_.set_faction(si.local_faction, data_.rules.constants.good_side_name, data_.rules.constants.evil_side_name);
            std::string_view prefix;
            if (const uint32_t fi = data_.rules.find_faction(si.local_faction); fi < data_.rules.factions.size())
                prefix = data_.rules.factions[fi].xml_text("Alternate_Icon_Prefix");
            ui_.atlas.set_alternate_prefix(prefix);
            audio_.begin_battle(si.player_factions);
            audio_.music(MusicScene::Battle, local_faction(), bview_.space(), battle_terrain());
        }
        if (!tb->attach_view_and_capture_initial(bview_, data_, &err)) {
            tb->owner().join();
            bench_fail("dedicated initial capture failed: " + err);
            return true;
        }
        tb->drain_into(bview_);
        driver_.bench.threaded_replay = tb;
        flow_.on(ScreenEvent::BattleShown);
        driver_.bench.retry_boxes = totals_.retry_boxes;
        return true;
    }
    if (!load_save_file(opt_.bench.save, bench_replay())) {
        // A scenario's own save that no longer loads (older format) is a changed scenario, as in alamo_headless --bench.
        driver_.scenario.not_comparable = opt_.bench.scenario_data && !opt_.bench.make;
        bench_fail(std::string(driver_.scenario.not_comparable ? "scenario changed, not comparable: " : "") + "the save " + opt_.bench.save + " did not load");
        return true;  // init succeeded: run() writes the failed report
    }
    if (bench_live_battle()) {
        bool ready = false;
#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
        const auto* ai = session_->battles() ? session_->battles()->tactical_ai() : nullptr;
        const auto* mode = session_->host().modes().top_tactical();
        if (bench_live_land()) {
            ready = mode && mode->kind() == objects::ModeKind::Land && ai && ai->controls(1) &&
                    data_.battle_settings.parallel_combat &&
                    data_.ai && data_.ai->tactical && data_.ai->tactical->amortize_ai &&
                    ai->world().ai_lane() == opt_.ai_lane;
        } else {
            ready = mode && mode->kind() == objects::ModeKind::Space && ai && ai->controls(1) && ai->controls(2) &&
                    data_.battle_settings.space_steering && data_.battle_settings.parallel_combat &&
                    data_.ai && data_.ai->tactical && data_.ai->tactical->amortize_ai &&
                    ai->world().ai_lane() == opt_.ai_lane;
        }
#endif
        if (!ready) {
            bench_fail(std::string(bench_live_label()) +
                       (bench_live_land() ? " requires tactical AI on land with live settings and the AI lane "
                                          : " requires two tactical AIs in space with live settings and the AI lane ") +
                       (opt_.ai_lane ? "on" : "off"));
            return true;
        }
        session_->set_assert_on_live_read_violation(true);
        if (opt_.profile) {
            // Keep the lane-only columns visible at zero in the inline reference.
            profile::register_zone("tac.ai.capture");
            profile::register_zone("tac.ai.collect");
        }
        js_->report_workers(gpu_.render_pool ? "simulation" : "shared");
        if (gpu_.render_pool) gpu_.render_pool->report_workers("render");
        const uint32_t render_workers = gpu_.render_pool ? gpu_.render_pool->worker_count() : 0;
        std::printf("%s: seed %u, %s, parallel combat on, amortization on, lane %s, "
                    "workers %u, background %u, crc every %u, profile %d\n", bench_live_label(), session_->spec().seed,
                    bench_live_land() ? "land AI 1" : "AI 1+2, steering on",
                    opt_.ai_lane ? "on" : "off", js_->worker_count() + render_workers,
                    gpu_.js->background_worker_count(), session_->host().crc_cadence(), opt_.profile);
        if (opt_.bench.make) {
            std::string err;
            if (!bench_order_engage(*session_, &err)) bench_fail(err);
        } else {
            // Session entry normally copies the replay. Record what the scheduler actually drains instead.
            recording_ = {};
            session_->record_to(&recording_);
        }
    }
    driver_.bench.retry_boxes = totals_.retry_boxes;
    if (session_->pause_requested()) {  // a game saved paused: the benchmark runs it
        toggle_pause();
        driver_.bench.autopilot.push_back("saved pause lifted at tick " + std::to_string(session_->host().frame()));
    }
    return true;
}

double App::bench_now() const { return bench_fixed() ? driver_.bench.clock.seconds() : ms_since(t0_) / 1000.0; }

float App::bench_alpha() const { return bench_measuring() ? driver_.bench.clock.alpha() : 1.0f; }

void App::bench_fail(std::string why) {
    if (auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay))
        tb->owner().request_stop();
    if (bench_done()) return;
    std::fprintf(stderr, "benchmark: %s\n", why.c_str());
    driver_.bench.failed = true;
    driver_.bench.error = std::move(why);
    if (driver_.bench.t_start != Clock::time_point{}) driver_.bench.wall = ms_since(driver_.bench.t_start) / 1000.0;
    driver_.bench.phase = BenchState::Phase::Done;
}

void App::bench_cancel() {
    if (bench_done()) return;
    bench_fail("cancelled (Escape)");
    driver_.bench.cancelled = true;
}

void App::bench_sample(const FrameTimes& closed) {
    if (driver_.bench.counted) {
        driver_.bench.frame_ms.push_back(closed.frame);
        driver_.bench.render_ms.push_back(closed.render);
        if (driver_.bench.ticked) driver_.bench.sim_ms.push_back(closed.sim);
    }
    driver_.bench.counted = driver_.bench.ticked = driver_.bench.tick_missed = false;  // the new frame's
}

void App::bench_step_sim() {
    if (bench_dedicated()) {
        auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay);
        if (!tb) return;
        const uint32_t drained = tb->drain_into(bview_, &ui_.bench_rt.pending_ticks);
        if (drained > 0) {
            driver_.bench.rt_ticks = tb->published_ticks();
            driver_.bench.ticked = true;
            ft_.ticks_ran = static_cast<uint8_t>(std::min<uint32_t>(drained, 255u));
        }
        if (tb->owner().failed()) bench_fail(tb->owner().error());
        return;
    }
    if (!bench_measuring() || !session_) return;  // the warm-up holds the sim
    // The story UI notifications raised since the last tick, in order, right before the next one (no tick may run between
    // a notification and its submission, and none does: this is the only place that ticks).
    const auto flush_story = [this] {
        for (const sim::StoryUiNotification& n : driver_.bench.story_pending)
            if (session_->notify_story_ui(n)) ++totals_.story_ui_sent;
        driver_.bench.story_pending.clear();
    };
    if (bench_fixed()) {
        if (!driver_.bench.clock.tick_due() || driver_.bench.clock.finished(opt_.bench.ticks)) return;
        flush_story();
        if (session_->tick()) {
            driver_.bench.clock.ticked();
            driver_.bench.ticked = true;
            post_tick();
        } else {
            driver_.bench.tick_missed = true;  // this frame does not count: it would draw the old tick under the new sub-frame
        }
        return;
    }
    if (driver_.bench.rt_ticks >= opt_.bench.ticks) return;
    const auto now = static_cast<uint32_t>(ms_since(t0_));
    flush_story();  // the host frame stays put until a tick, so "now" and "just before the next tick" are the same
    const auto start = Clock::now();
    if (session_->loop_iteration(now)) {
        ft_.logic = static_cast<float>(ms_since(start));
        motion_.tick();
        ++driver_.bench.rt_ticks;
        driver_.bench.ticked = true;
        post_tick();
    }
}

// BM3 --bench-trace N: every Nth measured tick one line per owner of the drawn battle's objects (count, centroid and the box they
// span, world units). Scene authoring only: where the fleets are, so a camera path can frame the fight.
void App::bench_trace() {
    if (opt_.bench.trace_every == 0 || !bench_measuring() || !driver_.bench.ticked || !bview_.active()) return;
    const uint64_t ran = bench_fixed() ? driver_.bench.clock.ticks() : driver_.bench.rt_ticks;
    if (ran % opt_.bench.trace_every != 0) return;
    struct Acc {
        uint32_t n = 0;
        double c[3] = {0, 0, 0};
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    };
    std::map<int32_t, Acc> by_owner;
    for (const render::SnapshotObject& o : bview_.frame().objects) {
        if (o.owner < 0 || (o.flags & render::kSnapDrawable) == 0) continue;
        Acc& a = by_owner[o.owner];
        const float p[3] = {o.position.x, o.position.y, o.position.z};
        ++a.n;
        for (int k = 0; k < 3; ++k) {
            a.c[k] += static_cast<double>(p[k]);
            a.lo[k] = std::min(a.lo[k], p[k]);
            a.hi[k] = std::max(a.hi[k], p[k]);
        }
    }
    const uint64_t trace_tick = published_battle_tick();
    for (const auto& [owner, a] : by_owner)
        std::printf("trace: tick %" PRIu64 " (run %" PRIu64 ") owner %d: %u objects, centroid %.0f %.0f %.0f, box %.0f..%.0f x %.0f..%.0f x %.0f..%.0f\n",
                    trace_tick, ran, owner, a.n, a.c[0] / a.n, a.c[1] / a.n, a.c[2] / a.n, static_cast<double>(a.lo[0]),
                    static_cast<double>(a.hi[0]), static_cast<double>(a.lo[1]), static_cast<double>(a.hi[1]), static_cast<double>(a.lo[2]),
                    static_cast<double>(a.hi[2]));
}

void App::bench_autopilot() {
    if (bench_dedicated()) return;
    if (!session_ || bench_done()) return;
    if (opt_.bench_reduced || bench_live_battle()) {
        if (screen() == Screen::BattleLoad && ui_.load.is_open() && ui_.load.ready() && !session_ui_.transition.pending() && !session_ui_.transition.intro()) {
            ui_.load.close();
            session_ui_.transition.load_begin(*this);
            if (!opt_.bench_reduced) audio_.music(MusicScene::Battle, local_faction(), bview_.space(), battle_terrain());
            return;
        }
        if (driver_.bench.phase != BenchState::Phase::Loading) {
            if (session_ui_.transition.choosing()) bench_fail("reduced replay: unsupported battle prompt");
            else if (session_ui_.transition.end_open()) bench_fail("reduced replay: unsupported battle-end screen");
            else if (session_ui_.story_summary_open) bench_fail("reduced replay: unsupported story summary");
            else if (totals_.retry_boxes != driver_.bench.retry_boxes) bench_fail("reduced replay: unsupported retry box");
            else if (ui_.gui.find(ui::dlg::kStory)) bench_fail("reduced replay: unsupported story dialog");
            else if (full_movie_.playing() || advisor_movie_.playing()) bench_fail("reduced replay: unsupported movie playback");
            else if (screen() != Screen::Battle) bench_fail("reduced replay: unsupported screen " + std::string(screen_name(screen())));
        }
        return;
    }
    const auto note = [this](const std::string& what) {
        const std::string line = what + " at tick " + std::to_string(session_ ? session_->host().frame() : 0);
        std::printf("benchmark: %s\n", line.c_str());
        driver_.bench.autopilot.push_back(line);
    };
    if (screen() == Screen::BattleLoad && ui_.load.is_open() && ui_.load.ready() && !session_ui_.transition.pending() && !session_ui_.transition.intro()) {
        ui_.load.close();  // as the Begin button (frame(): LoadScreenEvent::Begin)
        session_ui_.transition.load_begin(*this);
        audio_.music(MusicScene::Battle, local_faction(), bview_.space(), battle_terrain());
        note("load screen: Begin");
    }
    if (session_ui_.transition.choosing()) {
        answer_battle_prompt(opt_.bench.auto_resolve);
        note(opt_.bench.auto_resolve ? "battle prompt: Auto-Resolve" : "battle prompt: Begin");
    }
    if (session_ui_.transition.end_open() && ui_.gui.find(ui::dlg::kBattleEnd)) {
        ui_.gui.close(ui::dlg::kBattleEnd);
        ui::ScreenAction a;
        a.kind = ui::ScreenAction::Kind::BattleEndContinue;
        handle_screen_actions({a});
        note("battle-end screen: Continue");
    }
    if (session_ui_.story_summary_open && ui_.gui.find(ui::dlg::kStorySummary)) {  // a Story_Dialog_Popup chapter (holds the sim)
        ui_.gui.close(ui::dlg::kStorySummary);
        ui::ScreenAction a;
        a.kind = ui::ScreenAction::Kind::StorySummaryClosed;
        handle_screen_actions({a});
        note("story summary closed");
    }
    if (totals_.retry_boxes != driver_.bench.retry_boxes) {  // Activate_Retry_Dialog: the mission was lost - no answer keeps the run valid
        bench_fail("the mission was lost (retry box) at tick " + std::to_string(session_->host().frame()));
        return;
    }
    if (ui_.gui.find(ui::dlg::kStory)) {
        ui_.gui.close(ui::dlg::kStory);
        note("story dialog closed");
    }
    if (full_movie_.playing()) {
        const std::string name = full_movie_.name();
        session_ui_.story_ui.movie_done(name);  // STORY_MOVIE_DONE as at the movie's end, in the frame it started
        full_movie_.stop(audio_);
        note("movie " + name + " skipped");
    }
    if (advisor_movie_.playing()) advisor_movie_.stop(audio_);
}

void App::bench_frame_end() {
    using P = BenchState::Phase;
    BenchState& b = driver_.bench;
    if (b.phase == P::Done) return;
    auto* tb = threaded_bench_ptr(b.threaded_replay);
    if ((!session_ && !tb) || screen() == Screen::Menu || screen() == Screen::Quit || session_ui_.campaign_over) {
        bench_fail((!session_ && !tb) ? "no session" : session_ui_.campaign_over ? "the campaign ended" : "the session ended (screen " + std::string(screen_name(screen())) + ")");
        return;
    }
    const auto live_frame = [&]() {
        const uint64_t cur_frame = tb ? tb->current_frame() : session_->host().frame();
        return cur_frame;
    };
    const uint64_t cur_frame = (bview_.active() && !tb) ? published_battle_tick() : live_frame();
    const bool gameplay = in_gameplay();
    using Action = BenchState::Action;
    const auto action = b.step(opt_.bench, gameplay, gameplay && b.drawn && present_settled(), cur_frame);
    if (action == Action::Warmup || action == Action::Start) {
        if (action == Action::Start) {
            // BM2b: the warm-up's frame count varies from run to run; the measured frames start from an empty history and
            // the first jitter point.
            if (bench_fixed()) gpu_.renderer.reset_taa_history();
            b.t_start = b.t_progress = Clock::now();
            b.load_ms = ms_since(b.t_load);
            if (tb) tb->owner().begin_run(profile::now_ns());
            if (bench_live_battle()) {
                std::printf("frame_policy: %s, draw threads %u, particle steps %s, scene pose inline, streaming %s\n",
                            opt_.frame_policy.c_str(), bview_.ropt.threads, gpu_.serial_frames ? "inline" : "pool",
                            gpu_.js->serial() ? "inline" : "background");
            }
            std::printf("benchmark: measuring from tick %" PRIu64 " (%s) after %" PRIu64 " warm-up frames, %.1f s\n", b.start_tick,
                        screen_name(screen()), b.warmup_frames, ms_since(b.t_load) / 1000.0);
        } else if (ms_since(b.t_load) > kSettleLimitMs) {
            bench_fail("the presentation did not settle within 300 s");
        }
        return;
    }
    // BM2b: only a counted fixed frame enters the TAA history and advances the jitter cycle.
    if (action == Action::Keep) gpu_.renderer.keep_taa_frame();
    if (action == Action::Discard) {
        if (b.unsettled_run > opt_.bench.max_unsettled)
            bench_fail(std::to_string(b.unsettled_run) + " unsettled frames in a row at tick " + std::to_string(cur_frame));
        if (gpu_.renderer.discard_taa_frame()) ++b.taa_discarded;
    }
    bench_trace();  // BM3
    ft_.benchmark_sample = b.counted;
    bench_gpu_counted(b.counted);  // this frame's GPU timer scopes count only when the frame does
    if (b.counted) b.t_progress = Clock::now();
    else if (ms_since(b.t_progress) > kStallLimitMs) bench_fail("no measured frame for 60 s at tick " + std::to_string(cur_frame));
    const bool finished = bench_fixed() ? b.clock.finished(opt_.bench.ticks) : (tb ? (tb->owner().completed() && b.rt_ticks >= opt_.bench.ticks) : (b.rt_ticks >= opt_.bench.ticks));
    if (finished && !bench_done()) {
        b.wall = ms_since(b.t_start) / 1000.0;
        b.phase = P::Done;
    }
}

void App::bench_maybe_hold_present() {
    if (ui_.bench_rt.present_hold_done || opt_.bench_ctrl.hold_present_tick == 0 || !bench_measuring()) return;
    if (driver_.bench.rt_ticks < opt_.bench_ctrl.hold_present_tick) return;
    ui_.bench_rt.present_hold_done = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(opt_.bench_ctrl.hold_present_ms));
}

void App::bench_probe_local_click() {
    const uint64_t target = opt_.bench_ctrl.probe_local_click;
    if (ui_.bench_rt.local_click_probe_done || target == 0 || !bench_measuring() || !bview_.active()) return;
    const auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay);
    const bool during_hold = tb && opt_.bench_hold_tick == target && tb->owner().is_holding_tick();
    const bool reached = driver_.bench.rt_ticks >= target;
    if (!during_hold && !reached) return;
    ui_.bench_rt.local_click_probe_done = true;

    const auto pub = bview_.latest_publication();
    const auto facts = pub ? published_order_facts(*pub) : nullptr;
    uint32_t unit_id = 0;
    int32_t unit_owner = local_player();
    if (facts) {
        const auto pick_best = [&](bool require_local, bool require_voice) -> bool {
            for (const CopiedOrderUnit& u : facts->units) {
                if (!u.active || !u.alive) continue;
                if (require_local && u.owner != local_player()) continue;
                if (require_voice && (u.type >= data_.types.size() || data_.types.get_string(u.type, "SFXEvent_Select").empty()))
                    continue;
                unit_id = u.id;
                unit_owner = u.owner;
                return true;
            }
            return false;
        };
        if (!pick_best(true, true) && !pick_best(false, true) && !pick_best(true, false)) (void)pick_best(false, false);
    }

    bool flash = false;
    bool voice = false;
    if (unit_id != 0 && facts) {
        const commands::EventData ev = commands::ev::select({unit_id});
        battle_overlays_.on_local_order(ev, now_s_);
        flash = battle_overlays_.has_pulse(unit_id, now_s_);
        const uint64_t resp_before = audio_.stats().responses;
        GameAudioHost::OrderWorld world;
        world.copied = facts.get();
        world.tactical = true;
        world.local_player = unit_owner;
        audio_.respond(data_.types, ev, world);
        voice = audio_.stats().responses > resp_before;
    }
    const bool responded = flash || voice;
    std::printf("local_click_probe: tick=%" PRIu64 " frame=%" PRIu64
                " input_frame_response=%d flash=%d voice=%d latency_frames=0\n",
                target, ft_.frame_index, responded ? 1 : 0, flash ? 1 : 0, voice ? 1 : 0);
}

bool App::bench_write_event_log() const {
    if (opt_.bench_ctrl.event_log.empty()) return true;
    std::ostringstream out;
    out << "tick,sim_frame,snapshot_digest,hud_digest,transient_events,audio_cues,notice_cues,event_digest\n";
    for (const BenchTickEventRow& r : ui_.bench_rt.event_log) {
        char buf[160];
        std::snprintf(buf, sizeof buf,
                      "%" PRIu64 ",%" PRIu64 ",%016" PRIx64 ",%016" PRIx64 ",%u,%u,%u,%016" PRIx64 "\n",
                      r.tick, r.sim_frame, r.snapshot_digest, r.hud_digest,
                      r.transient_events, r.audio_cues, r.notice_cues, r.event_digest);
        out << buf;
    }
    return write_text_file(opt_.bench_ctrl.event_log, out.str());
}

// Write after the GPU ring has drained. Collect the heavy tick profile in a separate diagnostic run.
bool App::bench_write_samples() const {
    const std::string& path = opt_.bench.report;
    std::ostringstream frames;
    frames << "frame,tick,ticked,wall,wait,acquire,present,sim,post_tick,capture,pre_frame,prepare,world,draw_build,cull,sort,fill,record,"
              "post,hud_feed,hud_build,hud_record,audio,gpu,draws,units,pending_assets,logic,hud_copy,hud_bytes,start_ns,pub_completed_ns\n";
    for (const FrameTimes& f : overlay_.logged_frames()) {
        if (!f.benchmark_sample) continue;
        frames << f.frame_index << ',' << f.sim_tick << ',' << unsigned(f.ticks_ran) << ',' << f.frame << ',' << f.wait << ','
               << f.wait_acquire << ',' << f.wait_present << ',' << f.sim << ',' << f.snapshot << ',' << f.battle_capture << ','
               << f.pre_frame << ',' << f.prepare << ',' << f.world_render << ',' << (f.render_cull + f.render_sort + f.render_fill)
               << ',' << f.render_cull << ',' << f.render_sort << ','
               << f.render_fill << ',' << f.render_record << ',' << f.render_post << ',' << f.hud_feed << ',' << f.hud_build << ','
               << f.hud_record << ',' << f.audio << ',' << f.gpu_frame << ',' << f.draws << ',' << f.units << ',' << f.pending_assets << ',' << f.logic << ',' << f.hud_copy << ',' << f.hud_bytes << ',' << f.start_ns << ',' << f.pub_completed_ns << '\n';
    }
    if (!write_text_file(path + ".frames.csv", frames.str()) || !recording_.save(path + ".acmd")) return false;
    if (const auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay))
        if (!tb->write_owner_ticks_csv(path + ".owner_ticks.csv")) return false;
    if (!opt_.profile) return true;
    std::ostringstream ticks;
    ticks << "tick,total_ns";
    const auto zones = profile::zone_count();
    for (profile::ZoneId z = 0; z < zones; ++z) ticks << ',' << profile::zone_name(z);
    ticks << '\n';
    for (const auto& t : profile::snapshot()) {
        ticks << t.frame << ',' << t.total_ns;
        for (profile::ZoneId z = 0; z < zones; ++z) ticks << ',' << t.zone_ns[z];
        ticks << '\n';
    }
    return write_text_file(path + ".ticks.csv", ticks.str());
}

int App::bench_finish() {
    BenchState& b = driver_.bench;
    if (!bench_done()) bench_fail("stopped before the end (window closed or --frames reached)");
    if (b.counted && frame_t0_ != Clock::time_point{}) {  // the last measured frame was not closed by a next frame
        FrameTimes last = ft_;
        last.frame = static_cast<float>(ms_since(frame_t0_));
        bench_sample(last);
    }
    BenchReport r;
    r.mode = bench_mode_name(opt_.bench.mode);
    r.preset = opt_.bench.preset;
    r.save = opt_.bench.save;
    r.device = ctx_.caps().name;
    r.width = targets_.width;
    r.height = targets_.height;
    const VkPresentModeKHR pm = sc_.present_mode();
    r.present_mode = pm == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : pm == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "fifo";
    r.frame_cap = static_cast<int32_t>(display_.frame_cap);
    r.taa = taa_active(display_.profile.anti_alias);
    r.frames_per_tick = bench_fixed() ? opt_.bench.frames_per_tick : 0;
    r.target_ticks = opt_.bench.ticks;
    r.start_tick = b.start_tick;
    r.ticks = bench_fixed() ? b.clock.ticks() : b.rt_ticks;
    r.frames = b.frame_ms.size();
    r.warmup_frames = b.warmup_frames;
    r.unsettled_frames = b.unsettled;
    r.excluded_frames = b.excluded;
    r.forced_redraws = b.forced;
    r.taa_discarded = b.taa_discarded;
    r.wall_seconds = b.wall;
    r.frame_ms = frame_time_stats(b.frame_ms);
    r.render_ms = frame_time_stats(b.render_ms);
    r.sim_ms = frame_time_stats(b.sim_ms);
    r.load_ms = b.load_ms;  // bm3
    bench_hitches(b.frame_ms, r);
    r.screen = screen_name(screen());
    r.autopilot = b.autopilot;
    auto* tb = threaded_bench_ptr(b.threaded_replay);
    if (tb) {
        tb->owner().join();
        if (tb->owner().failed() && !b.failed) {
            b.failed = true;
            b.error = tb->owner().error();
        }
        r.ticks = tb->owner().ticks_completed();
        r.end_tick = tb->owner().final_frame();
        r.final_crc = final_crc(tb->owner().crc_log());
        if (!opt_.bench.crc_out.empty()) {
            std::string e;
            if (!tb->owner().crc_log().save(opt_.bench.crc_out, &e)) {
                std::fprintf(stderr, "benchmark: CRC log: %s\n", e.c_str());
                if (bench_live_battle() && !b.failed) {
                    b.failed = true;
                    b.error = std::string("cannot write ") + bench_live_label() + " CRC log: " + e;
                }
            }
        }
        if (opt_.bench_hold_tick > 0) {
            const auto& hs = tb->held_samples();
            double dist = 0.0;
            for (size_t i = 1; i < hs.size(); ++i) {
                const double dx = hs[i].eye_x - hs[i - 1].eye_x;
                const double dy = hs[i].eye_y - hs[i - 1].eye_y;
                const double dz = hs[i].eye_z - hs[i - 1].eye_z;
                dist += std::sqrt(dx * dx + dy * dy + dz * dz);
            }
            std::printf("held_tick: tick %" PRIu64 " held %u ms, %zu frames rendered during hold, camera moved %.2f units\n",
                        opt_.bench_hold_tick, opt_.bench_hold_ms, hs.size(), dist);
        }
    } else if (session_) {
        session_->host().capture_crc_now();  // the end tick on demand (checkpoint cadence)
        r.end_tick = session_->host().frame();
        r.final_crc = final_crc(session_->host().crc_log());
        if (!opt_.bench.crc_out.empty()) {
            std::string e;
            if (!session_->host().crc_log().save(opt_.bench.crc_out, &e)) {
                std::fprintf(stderr, "benchmark: CRC log: %s\n", e.c_str());
                if (bench_live_battle() && !b.failed) {
                    b.failed = true;
                    b.error = std::string("cannot write ") + bench_live_label() + " CRC log: " + e;
                }
            }
        }
    }
    if (tb) {
        (void)tb->drain_into(bview_, &ui_.bench_rt.pending_ticks, true);
        consume_published_battle_streams();
    } else if (bench_live_battle()) {
        consume_published_battle_streams();
    }
    if (!b.failed && bench_live_battle() && !opt_.bench_reduced) {
        if (const auto* as = session_ui_.battle.audio_stream.get()) {
            if (session_ui_.battle.audio_cursor.consumed_cursor() != as->committed_cursor() ||
                as->pending_count() != 0 || as->dropped_batches() != 0) {
                b.failed = true;
                b.error = std::string(bench_live_label()) + ": audio stream drain mismatch (consumed " +
                          std::to_string(session_ui_.battle.audio_cursor.consumed_cursor()) + " / committed " +
                          std::to_string(as->committed_cursor()) + ", pending " +
                          std::to_string(as->pending_count()) + ", dropped " +
                          std::to_string(as->dropped_batches()) + ")";
            }
        }
        if (!b.failed) {
            if (const auto* ns = session_ui_.battle.notice_stream.get()) {
                if (session_ui_.battle.notice_cursor.consumed_cursor() != ns->committed_cursor() ||
                    ns->pending_count() != 0 || ns->saturation_count() != 0) {
                    b.failed = true;
                    b.error = std::string(bench_live_label()) + ": notice stream drain mismatch (consumed " +
                              std::to_string(session_ui_.battle.notice_cursor.consumed_cursor()) + " / committed " +
                              std::to_string(ns->committed_cursor()) + ", pending " +
                              std::to_string(ns->pending_count()) + ", saturations " +
                              std::to_string(ns->saturation_count()) + ")";
                }
            }
        }
    }
    if (!b.failed && bench_live_battle() && session_ && session_->live_read_violations() > 0) {
        b.failed = true;
        b.error = std::string(bench_live_label()) + ": presentation live-session read violations (" +
                  std::to_string(session_->live_read_violations()) + ")";
    }
    if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency)) {
        plt->stop_and_join();
        std::printf("%s\n", plt->format_summary().c_str());
        if (!opt_.present_latency_out.empty() && !plt->write_csv(opt_.present_latency_out)) {
            std::fprintf(stderr, "present_latency: cannot write %s\n", opt_.present_latency_out.c_str());
            if (!b.failed) {
                b.failed = true;
                b.error = "cannot write present latency CSV " + opt_.present_latency_out;
            }
        }
        ui_.bench_rt.present_latency.reset();
    }
    if (!opt_.bench_ctrl.event_log.empty() && !bench_write_event_log()) {
        std::fprintf(stderr, "benchmark: cannot write event log %s\n", opt_.bench_ctrl.event_log.c_str());
        if (!b.failed) {
            b.failed = true;
            b.error = "cannot write event log " + opt_.bench_ctrl.event_log;
        }
    }
    if (!b.failed && bench_live_battle() && (!recording_.command_count() ||
        (!opt_.bench.make && recording_.to_bytes() != driver_.scenario.orders.to_bytes()))) {
        b.failed = true;
        b.error = std::string(bench_live_label()) + ": missing or mismatched admitted orders";
    }
    if (!b.failed && opt_.bench.verify && (session_ || tb)) {  // (a cancelled run is failed: no replay)
        r.presentation_check = crc_check() ? "match" : "diverged";
        if (r.presentation_check != "match") {
            b.failed = true;
            b.error = "the presentation on/off check diverged";
        }
    }
    bench_scenario_end(r);  // GPU timer scopes, the scenario's fingerprint check, --bench-make's scenario
    r.result = b.cancelled ? "cancelled" : b.failed ? "failed" : "ok";
    r.error = b.error;
    const std::string json = bench_report_json(r);
    std::printf("%s", json.c_str());
    std::printf("benchmark %s: %s, %" PRIu64 " ticks, %" PRIu64 " frames, frame ms median %.3f p99 %.3f worst %.3f, final CRC %016" PRIx64 "\n",
                r.mode.c_str(), r.result.c_str(), r.ticks, r.frames, r.frame_ms.median, r.frame_ms.p99, r.frame_ms.worst, r.final_crc);
    if (!opt_.bench.report.empty() && !write_text_file(opt_.bench.report, json)) {  // #137: a UTF-8 path
        std::fprintf(stderr, "benchmark: cannot write %s\n", opt_.bench.report.c_str());
        return 1;
    }
    if (b.cancelled) return game::kBenchExitCancelled;  // #160: 4, the menu shows "cancelled"
    return b.failed ? (driver_.scenario.not_comparable ? 3 : 1) : 0;  // 3: scenario changed, not comparable (as alamo_headless --bench)
}

}  // namespace alamo_game_app
