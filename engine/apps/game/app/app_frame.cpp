// alamo_game App: render, frame and the presentation on/off check (split from game_main.cpp).
#include <ctime>
#include <filesystem>
#include <sstream>

#include "game_app.hpp"
#include "alamo/ui/hud_font.hpp"
#include "present_latency.hpp"
#include "bench_threaded.hpp"
#include "app_mods.hpp"
#include "alamo/core/bytes.hpp"  // write_text_file

namespace alamo_game_app {

namespace {

// WM_CHAR text for GUI edit boxes: rhi::Window::take_text (printable characters only; Backspace / Enter / Tab / Esc reach
// the GUI as key presses).
std::u32string printable(std::u32string s) {
    std::u32string out;
    for (const char32_t c : s)
        if (c >= 0x20 && c != 0x7F) out.push_back(c);
    return out;
}

std::vector<GpuScopeSample> copy_gpu_scopes(const rhi::GpuTimer& timer) {
    std::vector<GpuScopeSample> out;
    out.reserve(timer.results().size());
    for (const rhi::GpuTimerResult& r : timer.results()) out.push_back({r.name, static_cast<float>(r.ms)});
    return out;
}

std::string profile_captures_dir(const std::string& profile_out) {
    if (!profile_out.empty()) {
        const std::filesystem::path parent = host_path(profile_out).parent_path();
        if (!parent.empty()) return host_utf8(parent);
    }
    const std::string la = env_utf8("LOCALAPPDATA");
    std::error_code ec;
    const std::filesystem::path dir = !la.empty() ? host_path(la) / "alamo" / "Profiles"
                                                  : std::filesystem::temp_directory_path(ec) / "alamo_profiles";
    return host_utf8(dir);
}

}  // namespace

profile::Mode App::current_profile_mode() const {
    if (screen() == Screen::Galactic && gview_.attached()) return profile::Mode::Galactic;
    if (screen() == Screen::Battle && bview_.active())
        return bview_.space() ? profile::Mode::SpaceBattle : profile::Mode::LandBattle;
    return profile::Mode::Menu;
}

rhi::GpuTimer* App::live_gpu_timer() {
    return !bench_active() && tools_.overlay.want_gpu_timer() && tools_.overlay.gpu_on() && gpu_.timer.enabled() ? &gpu_.timer : nullptr;
}

void App::live_gpu_begin(rhi::Frame& f, VkCommandBuffer cmd) {
    tools_.overlay.set_gpu_frame_scope(UINT32_MAX);
    if (!tools_.overlay.want_gpu_timer()) return;
    if (!tools_.overlay.gpu_tried()) {
        const uint32_t slots = gpu_.ring.frames_in_flight();
        const bool ok = gpu_.timer.init(ctx_, slots, 512);
        tools_.overlay.set_gpu_init(ok, slots);
        if (!ok) std::printf("profile: no GPU timestamps on this queue (no GPU pass timings)\n");
    }
    if (!tools_.overlay.gpu_on()) return;
    const uint32_t slot = f.slot();
    gpu_.timer.begin_frame(cmd, slot);
    if (tools_.overlay.gpu_slot_valid(slot)) tools_.overlay.record_gpu_slot(slot, copy_gpu_scopes(gpu_.timer));
    tools_.overlay.mark_gpu_slot(slot, frames_, ft_.start_ns, current_profile_mode());
    tools_.overlay.set_gpu_frame_scope(gpu_.timer.begin_scope(cmd, "frame"));
}

void App::live_gpu_end(VkCommandBuffer cmd) {
    const uint32_t scope = tools_.overlay.gpu_frame_scope();
    if (tools_.overlay.gpu_on() && scope != UINT32_MAX) gpu_.timer.end_scope(cmd, scope);
    tools_.overlay.set_gpu_frame_scope(UINT32_MAX);
}

void App::live_gpu_flush() {
    if (!tools_.overlay.gpu_on() || !gpu_.timer.enabled()) return;
    gpu_.ring.wait_idle();
    const uint32_t n = tools_.overlay.gpu_slot_count();
    std::vector<uint32_t> order;
    order.reserve(n);
    for (uint32_t slot = 0; slot < n; ++slot)
        if (tools_.overlay.gpu_slot_valid(slot)) order.push_back(slot);
    std::sort(order.begin(), order.end(),
              [&](uint32_t a, uint32_t b) { return tools_.overlay.gpu_slot_frame(a) < tools_.overlay.gpu_slot_frame(b); });
    for (const uint32_t slot : order) {
        if (!gpu_.timer.collect(slot)) continue;
        tools_.overlay.record_gpu_slot(slot, copy_gpu_scopes(gpu_.timer));
    }
}

void App::draw_console(ui::HudDrawList& dl, const ui::HudCanvas& c) {
    auto& fonts = *ui_.fonts;
    ui::HudTextStyle st;
    st.font = fonts.font("Consolas", 12.0f, c.font_height());
    if (st.font < 0) return;
    const float h = static_cast<float>(std::max(12, fonts.metrics(st.font).line_height));
    const float width = static_cast<float>(c.screen_width);
    const float height = static_cast<float>(c.screen_height) * 0.55f;
    ui::HudQuad box;
    box.min = c.pixel_to_canvas(0, height);
    box.max = c.pixel_to_canvas(width, 0);
    box.color = {8, 14, 23, 237};
    dl.add(ui::kHudLayers - 1, ui::HudList::Alpha, box);
    float y = height - h;
    const auto row = [&](const std::string& s, ui::Rgba8 color) {
        st.color = color;
        ui::add_text(dl, ui::kHudLayers - 1, ui::HudList::Text, fonts, c, ui::utf8_to_utf32(s), c.pixel_to_canvas(10, y), st);
        y -= h;
    };
    row("> " + tools_.console.line() + "_", {115, 240, 214, 255});
    auto lines = log::recent();
    const size_t logs = lines.size();
    std::istringstream reply(tools_.console.response());
    for (std::string line; std::getline(reply, line);) lines.push_back(std::move(line));
    const size_t rows = static_cast<size_t>(std::max(1.0f, y / h));
    const size_t skip = std::min(tools_.console.scroll(), lines.size() > rows ? lines.size() - rows : 0);
    for (size_t i = lines.size() - skip; i > 0 && y >= h * 0.5f; --i)
        row(lines[i - 1], i > logs ? ui::Rgba8{255, 215, 131, 255} : ui::Rgba8{211, 225, 242, 255});
}

void App::toggle_profile_capture() {
    if (!tools_.overlay.capturing()) {
        tools_.overlay.begin_capture(now_s_, frames_);
        std::printf("profile: live capture started (press Shift+F11 to stop and save)\n");
        return;
    }
    live_gpu_flush();
    const FrameOverlay::CaptureData cap = tools_.overlay.end_capture(now_s_, opt_.profile);
    const std::string dir = profile_captures_dir(opt_.profile_out);
    std::error_code ec;
    std::filesystem::create_directories(host_path(dir), ec);
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char stem[64];
    std::snprintf(stem, sizeof stem, "profile_%04d%02d%02d_%02d%02d%02d", local.tm_year + 1900, local.tm_mon + 1,
                  local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
    const std::filesystem::path base = host_path(dir) / stem;
    const std::string txt_path = host_utf8(std::filesystem::path(base).concat(".txt"));
    const std::string trace_path = host_utf8(std::filesystem::path(base).concat(".trace.json"));
    const std::string report_text =
        FrameOverlay::format_frame_report(cap.frames, cap.gpu, opt_.profile_budget) + "\n" +
        profile::format_mode_reports(cap.ticks, opt_.profile_budget);
    const std::string trace_json = FrameOverlay::format_chrome_trace(cap.frames, cap.gpu, cap.ticks);
    const bool ok_txt = !txt_path.empty() && write_text_file(txt_path, report_text);
    const bool ok_trace = !trace_path.empty() && write_text_file(trace_path, trace_json);
    if (ok_txt && ok_trace) {
        std::printf("profile: captured %.1f s (%zu frames, %zu ticks, %zu GPU frames)\n  report: %s\n  trace:  %s\n",
                    cap.duration_s, cap.frames.size(), cap.ticks.size(), cap.gpu.size(), txt_path.c_str(), trace_path.c_str());
        tools_.overlay.set_status(std::string("saved ") + stem + ".{txt,trace.json}", now_s_ + 6.0);
    } else {
        log::errorf("profile", "capture write failed (%s / %s)", txt_path.c_str(), trace_path.c_str());
        tools_.overlay.set_status("profile save failed (see console)", now_s_ + 6.0);
    }
}

// [port] #2011 (docs/DECISIONS.md "Graphics and display") Ctrl+F11: the overlay's next place, kept in the video options. The toast shows it when the panel is hidden.
void App::move_overlay() {
    tools_.overlay.set_anchor(next_overlay_anchor(tools_.overlay.anchor()));
    display_.profile.overlay_anchor = tools_.overlay.anchor();
    save_video_options();
    std::string place = overlay_anchor_name(tools_.overlay.anchor());
    std::replace(place.begin(), place.end(), '_', ' ');
    tools_.overlay.set_status("F11 overlay: " + place, now_s_ + 2.0);
}

// The HUD the overlay stays clear of: every part that has a place in the command bar and minimap shells, shown or not (so the
// overlay does not jump with the selection), the hero portraits and the objectives.
std::vector<PixelRect> App::overlay_hud_boxes(const ui::HudCanvas& canvas) const {
    std::vector<PixelRect> out;
    const auto add = [&](ui::Vec2f min, ui::Vec2f max) {
        const ui::Vec2f a = canvas.canvas_to_pixel(min.x, max.y), b = canvas.canvas_to_pixel(max.x, min.y);
        if (b.x > a.x && b.y > a.y) out.push_back({a.x, a.y, b.x, b.y});
    };
    const auto add_shell_parts = [&](const ui::HudLayout& layout) {
        for (uint32_t i = 0; i < ui_.components.size(); ++i) {
            const ui::ComponentPlacement& p = layout.placement(i);
            if (!p.placed || !p.from_bone) continue;
            const ui::Vec2f half{0.5f * p.size.x, 0.5f * p.size.y};
            add({p.rect_center.x - half.x, p.rect_center.y - half.y}, {p.rect_center.x + half.x, p.rect_center.y + half.y});
        }
    };
    if (screen() == Screen::Galactic) {
        add_shell_parts(ui_.galactic_hud.layout());
        if (const ui::HeroPanel& heroes = session_ui_.panels.heroes; heroes.open())
            for (const ui::HudHitBox& b : heroes.hit_boxes()) add(b.min, b.max);
        add(ui_.galactic_hud.stats().objectives_min, ui_.galactic_hud.stats().objectives_max);
    } else if (screen() == Screen::Battle) {
        add_shell_parts(ui_.tactical_hud.layout());
        add(ui_.tactical_hud.stats().objectives_min, ui_.tactical_hud.stats().objectives_max);
    }
    return out;
}

// The frame input of a script step that does nothing (no keys, the cursor centred, no edge scrolling).
ui::InputFrame App::idle_frame() const {
    ui::InputFrame f;
    f.time = static_cast<double>(frames_) / 30.0;
    f.dt = 1.0f / 30.0f;
    f.width = targets_.width;
    f.height = targets_.height;
    f.mouse_x = static_cast<int32_t>(targets_.width / 2);
    f.mouse_y = static_cast<int32_t>(targets_.height / 2);
    f.mouse_inside = false;  // no edge scrolling
    return f;
}

// ------------------------------------------------------------------------------------------------ render
void App::resize_ui() {
    const GameViewRect v = view();
    ui_.resize(v.width, v.height, display_.ui_scale);
    resize_panels();
}

void App::resize_panels() {
    const GameViewRect v = view();
    // The side panels (hero / market / slice / sabotage / corruption / hack) follow the same canvas; their shells re-anchor.
    const float s = static_cast<float>(display_.ui_scale) / 100.0f;
    for (ui::HudPanel* p : session_ui_.panels.all()) {
        p->set_ui_scale(s);
        p->resize(v.width, v.height);
        if (ui_.panel_shells_ok) ui_.panel_shells.apply(p->layout());
    }
}

void App::rebuild_targets() {
    const GameViewRect v = view();
    gpu_.ring.wait_idle();
    targets_.destroy(gpu_.alloc);
    if (!targets_.create(gpu_.alloc, gpu_.ring.frames_in_flight(), v.width, v.height))
        std::printf("video: frame targets %ux%u not created\n", v.width, v.height);
    resize_ui();
}

bool App::present_settled() const {
    if (screen() == Screen::Galactic) return gview_.settled() && draw_stats_.pending_pipeline == 0 && draw_stats_.translation_pending == 0;
    if (screen() == Screen::Battle || screen() == Screen::BattleLoad || (screen() == Screen::Menu && demo_session() && bview_.active()))
        return bview_.settled(draw_stats_);
    return true;
}

bool App::in_gameplay() const {
    return (screen() == Screen::Galactic || screen() == Screen::Battle) && !ui_.load.is_open() && !session_ui_.transition.pending() &&
           !session_ui_.transition.intro() && !menu_.paused && !session_ui_.transition.end_open() && !session_ui_.story_summary_open && !ui_.gui.has_focus();
}

bool App::render_frame() {
    const profile::WorkloadScope render_workload(profile::Workload::Render);
    driver_.bench.drawn = false;  // BM2a: set once this frame is submitted
    if (opt_.inject_device_lost && frames_ >= opt_.inject_device_lost) ctx_.device_loss().inject_for_testing(rhi::DeviceOp::Submit);
    if (ctx_.device_lost()) return false;  // #1961: App::run ends the game
    if (!sc_.valid() || win_.minimized()) {
        if (bview_.active()) {
            bview_.drain_minimized();
            if (session_ui_.battle.audio_stream) session_ui_.battle.audio_cursor.drain_without_draw(*session_ui_.battle.audio_stream, audio_, data_.types);
            if (session_ui_.battle.notice_stream) present_battle_notices(session_ui_.battle.notice_stream->committed_cursor());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        return true;
    }
    if (bview_.active()) {
        const auto pf0 = Clock::now();
        // Selection circles and paths come from the last HUD build. The grid must reach the fog upload before acquire.
        game::BattleOverlayInput in;
        in.battle = screen() == Screen::Battle;
        in.space = bview_.space();
        in.list_open = ui_.tactical_hud.reinforce_list_open();
        in.selection_visible = in.battle && !opt_.bench_reduced && !cinematic_hides_hud() && !story_.linked().input_blocked();
        if (in.selection_visible) {
            in.circles = ui_.tactical_hud.selection_blobs();
            in.selection.assign(session_ui_.orders.selection().begin(), session_ui_.orders.selection().end());
            std::sort(in.selection.begin(), in.selection.end());
        }
        bview_.pre_frame(battle_overlays_.frame(session_ui_.battle.targeting, hud_consts_, std::move(in), now_s_));
        ft_.pre_frame += static_cast<float>(ms_since(pf0));
    }
    const auto wait0 = Clock::now();
    rhi::Frame* f = gpu_.ring.begin_frame();
    if (!f) return false;
    uint32_t image = 0;
    const rhi::SwapchainStatus as = sc_.acquire(f->acquire_semaphore(), image);
    const float acq_ms = static_cast<float>(ms_since(wait0));
    ft_.wait_acquire += acq_ms;
    ft_.wait += acq_ms;
    if (as == rhi::SwapchainStatus::DeviceLost) return false;
    if (as == rhi::SwapchainStatus::OutOfDate || as == rhi::SwapchainStatus::Minimized || as == rhi::SwapchainStatus::Error) {
        gpu_.ring.end_frame(*f);
        gpu_.ring.wait_idle();
        if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency)) plt->pause_for_swapchain_change();
        sc_.recreate(win_.width(), win_.height());
        return as != rhi::SwapchainStatus::Error;
    }
    VkCommandBuffer cmd = f->cmd();
    if (bench_active()) bench_gpu_begin(*f, cmd);  // GPU timer scopes (the slot's last results, "frame" opens)
    else live_gpu_begin(*f, cmd);
    gpu_.crumbs.begin_frame(f->slot(), frames_);
    rhi::GpuPassScope whole_frame({ctx_, nullptr, &gpu_.crumbs}, cmd, "frame");
    const rhi::DeviceFns& fn = ctx_.vkd();
    const auto ra0 = Clock::now();
    const rhi::AcquireResult acq = gpu_.up.record_acquires(cmd);
    ft_.record_acquires += static_cast<float>(ms_since(ra0));
    gpu_.renderer.set_time(static_cast<float>(now_s_));
    const auto uu0 = Clock::now();
    gview_.record_portraits(*f, cmd);  // planet portraits: before the main pass
    const double page_budget = (screen() == Screen::Battle || screen() == Screen::Galactic) && !ui_.load.is_open() ? 1.5 : 0.0;
    ui_.upload_pages(gpu_, gview_.portraits(), page_budget);
    ft_.ui_upload += static_cast<float>(ms_since(uu0));
    const FrameTargets::Slot& slot = targets_.slots[f->slot() % targets_.slots.size()];
    const uint32_t w = targets_.width, h = targets_.height;
    render::PassTarget pt;
    pt.color = slot.color.handle;
    pt.color_view = slot.color.view;
    pt.extent = {w, h};
    pt.color_after = rhi::ImageState::TransferSrc;
    // World.
    bool ok = true;
    draw_stats_ = {};
    const bool galactic = screen() == Screen::Galactic && gview_.attached();
    bool camera_ready = false;
#ifdef ALAMO_DEV_TOOLS
    ui::CameraParams debug_camera;
#endif
    const bool battle_view = (screen() == Screen::Battle || screen() == Screen::BattleLoad || (screen() == Screen::Menu && demo_session())) && bview_.active();
    const int world_view = galactic ? 1 : battle_view ? 2 : 0;
    if (camera_.change_world(world_view)) gpu_.renderer.reset_taa_history();
    if (world_view != 2) {  // #66 no fade outlives the battle view; a new battle's camera starts its own count
        gpu_.frame_fade.reset();
        session_ui_.battle.camera.overview_seen = bview_.camera().overview_changes();
    }
    // the Anti-Aliasing list (t11; one mode since 2026-11-13) and the Upscaler / Upscaler Quality lists (2026-11-13)
    apply_aa_options(gview_.ropt, display_.profile.anti_alias, display_.profile.upscaler, display_.profile.upscale_quality);
    bview_.ropt.taa = gview_.ropt.taa;
    bview_.ropt.taa_weight = gview_.ropt.taa_weight;
    bview_.ropt.upscaler = gview_.ropt.upscaler;  // [port] the Upscaler list
    bview_.ropt.upscale_quality = gview_.ropt.upscale_quality;
    {
        const float ms = fsr_last_s_ >= 0.0 && now_s_ >= fsr_last_s_ ? static_cast<float>((now_s_ - fsr_last_s_) * 1000.0) : 0.0f;
        fsr_last_s_ = now_s_;
        gview_.ropt.frame_ms = bview_.ropt.frame_ms = std::min(ms, 100.0f);  // FSR's frame time (0: the renderer's 16.6 ms)
    }
    bview_.ropt.smaa = gview_.ropt.smaa;
    bview_.ropt.msaa = gview_.ropt.msaa;
    bview_.ropt.ambient_occlusion = display_.profile.advanced.ambient_occlusion;  // land battles only (render skips space / galactic)
    // The original's detail options on top of each view's own frame options (copies: the views keep theirs).
    render::RecordOptions gro = gview_.ropt, bro = bview_.ropt;
    gro.taa_provisional = bro.taa_provisional = bench_taa_provisional();  // BM2b: an uncounted frame leaves the TAA history
    if (display_.detail_options) {
        apply_detail_options(gro, display_.profile.advanced);
        apply_detail_options(bro, display_.profile.advanced);
        // t11: the settings with their own renderer entry points (texture mips, particle slots).
        gpu_.renderer.set_texture_reduction(texture_reduction(display_.profile.advanced.texture));
        gview_.set_particle_detail(particle_detail(display_.profile.advanced.particle));
        bview_.set_particle_detail(particle_detail(display_.profile.advanced.particle));
        // blob shadows follow the Shadow detail option: Off / Low / Medium / High = retail's ShadowDetail 0..3 (#1023).
        bview_.set_shadow_detail(shadow_level(display_.profile.advanced.shadow));
    }
    // [port: Gabriel] Render Scale (Advanced video): the share of the window's pixels the galactic / battle scene is drawn with.
    gro.render_scale = bro.render_scale = render_scale_value(display_.profile.advanced.render_scale);
    rhi::GpuTimer* const gpu_timer = bench_active() ? bench_gpu_timer() : live_gpu_timer();
    gro.gpu_timer = bro.gpu_timer = gpu_timer;  // renderer GPU pass scopes
    const rhi::PassMarks marks{ctx_, gpu_timer, &gpu_.crumbs};
    if (galactic) {
        ui::CameraParams cp = gview_.camera_params(w, h);
        bench_camera(cp, 1, w, h);  // a scenario's scripted camera
        const auto prep0 = Clock::now();
        // #727 0x2be640: the galactic pause, the mode's pause count (GalacticSim::paused: the battle banner, a story block)
        // or the player's pause, from its request on.
        const bool galaxy_paused = galaxy() ? galaxy()->paused()
                                            : (game::live_session_host_ptr(session_ui_.live_sim) &&
                                               session_ui_.live_story.state.galaxy_paused);  // #2061: the owner's
        gview_.set_paused(pause_requested_now() || galaxy_paused);
        gview_.set_zoom_planet(session_ui_.zoom_planet);  // #1245
        {  // #1027 the battle banner's planet runs the red colour cycle (0x3ca480 flag 1 while the banner is up)
            uint32_t bp = 0;
            if (const galactic::GalacticSim* g = galaxy(); g && session_ui_.transition.choosing() && session_ui_.transition.prompt.planet != kInvalidPlanet &&
                                                         session_ui_.transition.prompt.planet < g->planets().size() &&
                                                         g->store().exists(g->planets()[session_ui_.transition.prompt.planet].object))
                bp = static_cast<uint32_t>(g->store().id(g->planets()[session_ui_.transition.prompt.planet].object));
            else if (!session_ && session_ui_.transition.choosing() && session_ui_.transition.prompt.planet != kInvalidPlanet)
                if (const auto snap = gview_.latest_snapshot(); snap && session_ui_.transition.prompt.planet < snap->planets.size())
                    bp = static_cast<uint32_t>(snap->planets[session_ui_.transition.prompt.planet].id);  // #2061: published
            gview_.set_battle_planet(bp);
        }
        gview_.prepare(render_alpha(), now_s_, session_ui_.selected_planet, &cp);
        ft_.prepare += static_cast<float>(ms_since(prep0));
        gview_.use_scene(gpu_);
        const auto wr0 = Clock::now();
        render::DrawTiming rdt{};
        ok = gpu_.renderer.render(*f, cmd, pt, ui::to_view_matrices(cp, w, h), gview_.main, render::DrawMode::Lit, gro, &draw_stats_,
                                  &rdt, gview_.background);
        ft_.world_render += static_cast<float>(ms_since(wr0));
        ft_.render_cull += static_cast<float>(rdt.cull_ms);
        ft_.render_sort += static_cast<float>(rdt.sort_ms);
        ft_.render_fill += static_cast<float>(rdt.fill_ms);
        ft_.render_record += static_cast<float>(std::max(0.0, rdt.record_ms - rdt.post_ms));
        ft_.render_post += static_cast<float>(rdt.post_ms);
    } else if (battle_view) {
        const auto prep0 = Clock::now();
        cine().render_alpha = render_alpha();
        {
            const game::GameSession::ScopedPresentationGuard pres_guard;
            bview_.prepare(gpu_, cine().render_alpha);
        }
        if (const auto& pub = bview_.drawn_publication()) {
            ft_.drawn_tick = static_cast<double>(pub->timing.tick) - 1.0 + static_cast<double>(cine().render_alpha);
            ft_.drawn_period_ms = pub->timing.period_ms;
        }
        ft_.prepare += static_cast<float>(ms_since(prep0));
        bview_.use_scene(gpu_);
        ui::CameraParams cp = bview_.camera_params(w, h);
        bro.warm_scene_hook = demo_session();
        bro.tactical_overview = !bro.space && bview_.camera().shown_overview_level() > 0;
        camera_ready = cinematic_camera(cp) || driver_.demo.shot_start >= 0.0;
        bench_camera(cp, 2, w, h);  // a scenario's scripted camera replaces the drawn view in a benchmark run
#ifdef ALAMO_DEV_TOOLS
        if (bview_.debug) debug_camera = cp;
#endif
        const float env_scale = display_.detail_options ? environment_fade_scale(display_.profile.advanced.environment) : 1.0f;  // Environment detail [M]
        gpu_.renderer.set_object_fade(cp.fade_begin * env_scale, cp.fade_end * env_scale);
        for (int i = 0; i < 4; ++i) pt.clear[i] = bview_.clear_color(i);
        const auto wr0 = Clock::now();
        render::DrawTiming rdt{};
        ok = gpu_.renderer.render(*f, cmd, pt, ui::to_view_matrices(cp, w, h), bview_.main, render::DrawMode::Lit, bro, &draw_stats_,
                                  &rdt, bview_.sky);
        // #66 FrameEffectAlpha over the world, before the HUD (0x25fb30 runs before the GUI draw 0x28c520).
        const uint32_t changes = bview_.camera().overview_changes();
        if (changes > session_ui_.battle.camera.overview_seen) gpu_.frame_fade.request();
        session_ui_.battle.camera.overview_seen = changes;
        const render::FrameFade::Step fs = gpu_.frame_fade.frame(dt_);
        const rhi::GpuPassScope fade_gpu_scope(marks, cmd, "fade");
        if (ok && (fs.alpha > 0.0f || fs.capture) &&
            !gpu_.renderer.apply_frame_fade(*f, cmd, slot.color.handle, slot.color.view, slot.color.vk_format(), {w, h},
                                            rhi::ImageState::TransferSrc, rhi::ImageState::TransferSrc, fs.alpha, fs.capture) &&
            fs.capture)
            gpu_.frame_fade.capture_failed();
        ft_.world_render += static_cast<float>(ms_since(wr0));
        ft_.render_cull += static_cast<float>(rdt.cull_ms);
        ft_.render_sort += static_cast<float>(rdt.sort_ms);
        ft_.render_fill += static_cast<float>(rdt.fill_ms);
        ft_.render_record += static_cast<float>(std::max(0.0, rdt.record_ms - rdt.post_ms));
        ft_.render_post += static_cast<float>(rdt.post_ms);
    } else {
        render::RecordOptions ro;
        ro.shadows = false;
        ro.space = true;
        ro.post = false;
        gpu_.renderer.set_scene_hook(nullptr);
        ok = gpu_.renderer.render(*f, cmd, pt, ui::hud_ortho_view(ui_.gui.canvas(), ui::kHudCameraComponents), {}, render::DrawMode::Unlit, ro,
                                  &draw_stats_);
    }
    // HUD + dialogs.
    bool fast_forward = false;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    if (battle_view && bview_.active()) {
        if (const auto pub = bview_.latest_publication()) {
            if (const auto hc = published_hud_copy(*pub); hc && hc->has_full_data())
                fast_forward = hc->meta().fast_forward;
        }
    } else
#endif
    {
        fast_forward = session_ && session_->fast_forward_active();
        // #2034 / #2061: the dedicated owner's published fast mode; unlit while paused, as fast_forward_active
        if (!session_) fast_forward = fast_forward_now() && !pause_requested_now();
    }
    ui_.galactic_hud.buttons().set_fast_forward(fast_forward);
    ui_.tactical_hud.buttons().set_fast_forward(fast_forward);
    ui::HudDrawList hud_list, dialogs;
    const ui::HudCanvas* canvas = &ui_.gui.canvas();
    ui::ShellDrawer* drawer = nullptr;
    const ui::ShellSet* shells = nullptr;
    const ui::HudLayout* layout = nullptr;
    std::vector<ui::GalacticPlanetInfo> planets;
    if (galactic) {
        ui::GalacticHudFrame gf;
        const auto hf0 = Clock::now();
        build_galactic_hud(gf, planets);
        ft_.hud_feed += static_cast<float>(ms_since(hf0));
        gf.advisor = advisor_movie_frame();
        const auto hb0 = Clock::now();
        ui_.galactic_hud.build(gf);
        ft_.hud_build += static_cast<float>(ms_since(hb0));
        // The shells the build wants shown (organiser, the two battle-prompt shells); re-applied to the layout on a change.
        bool shells_changed = false;
        for (const ui::GalacticShellVisibility& v : ui_.galactic_hud.shell_visibility())
            for (const ui::ShellSet::Shell& s : ui_.galactic_shells.shells())
                if (s.component == v.component && s.visible != v.visible) {
                    ui_.galactic_shells.set_visible(v.component, v.visible);
                    shells_changed = true;
                }
        if (shells_changed) ui_.galactic_shells.apply(ui_.galactic_hud.layout());
        hud_list = ui_.galactic_hud.draw_list();
        canvas = &ui_.galactic_hud.canvas();
        if (ui_.galactic_shells_ok) {
            drawer = &ui_.galactic_drawer;
            shells = &ui_.galactic_shells;
            layout = &ui_.galactic_hud.layout();
        }
    } else if (screen() == Screen::Battle && battle_view && !opt_.bench_reduced && !cinematic_hides_hud()) {  // no HUD during the cinematic or reduced replay
        build_tactical_hud();
        // #1037 / #1485: sync dynamic tactical shells (pause_shell, i_main_reinforce) and re-apply to layout on change.
        bool tac_shells_changed = false;
        if (const int32_t ps = ui_.tactical_hud.pause_shell(); ps >= 0)
            if (const ui::ShellSet::Shell* s = ui_.tactical_shells.find(static_cast<uint32_t>(ps));
                s && s->visible != ui_.tactical_hud.pause_shell_shown()) {
                ui_.tactical_shells.set_visible(static_cast<uint32_t>(ps), ui_.tactical_hud.pause_shell_shown());
                tac_shells_changed = true;
            }
        if (const int32_t rs = ui_.tactical_hud.reinforce_shell(); rs >= 0)
            if (const ui::ShellSet::Shell* s = ui_.tactical_shells.find(static_cast<uint32_t>(rs))) {
                const bool vis = ui_.tactical_hud.reinforce_shell_shown();
                const int32_t alt = ui_.tactical_hud.reinforce_shell_alt();
                if (s->visible != vis) {
                    ui_.tactical_shells.set_visible(static_cast<uint32_t>(rs), vis);
                    tac_shells_changed = true;
                }
                if (s->alt != alt) {
                    ui_.tactical_shells.set_alt(static_cast<uint32_t>(rs), alt);
                    tac_shells_changed = true;
                }
            }
        if (tac_shells_changed) ui_.tactical_shells.apply(ui_.tactical_hud.layout());
        canvas = &ui_.tactical_hud.canvas();
        hud_list = ui_.tactical_hud.draw_list();
        if (ui_.tactical_shells_ok && !ui_.tactical_hud.screen_hidden()) {
            drawer = &ui_.tactical_drawer;
            shells = &ui_.tactical_shells;
            layout = &ui_.tactical_hud.layout();
        }
    }
    // ui2 t06 (legacy docs/re/STORY_PRESENTATION_REWARDS.md 5.6): SHOW_COMMAND_BAR 0 hides the command bar and the HUD built on it (a hide
    // counter: nested hides need matching shows); the story overlay, dialogs and cursor stay.
    if (session_ui_.presenter.command_bar_hidden() && (galactic || (screen() == Screen::Battle && battle_view))) {
        hud_list = ui::HudDrawList{};
        drawer = nullptr;
        shells = nullptr;
        layout = nullptr;
    }
    // HUD advisor loop: the galactic and battle HUDs draw it in Movie_galactic / Movie_tactical (FIXPASS_GALACTIC §4.2);
    // elsewhere 200 x 200 px, top-left [port].
    if (screen() != Screen::Battle && !galactic && advisor_loop_shown()) {
        // STRATEGIC_GAPS §7.3: PrimAlpha (straight alpha) for a Movies.xml Alpha movie, PrimOpaque otherwise.
        ui::add_movie_quad(dialogs, 0, canvas->pixel_to_canvas(16.0f, 216.0f), canvas->pixel_to_canvas(216.0f, 16.0f), kAdvisorPage,
                           advisor_movie_.alpha());
    }
    if (full_movie_.has_frame() && (screen() == Screen::Movie || full_movie_.playing())) {  // full-screen movie (2D scene layer 0)
        ui::HudQuad q;
        q.min = canvas->pixel_to_canvas(0.0f, static_cast<float>(h));
        q.max = canvas->pixel_to_canvas(static_cast<float>(w), 0.0f);
        q.color = {255, 255, 255, 255};
        q.page = kMoviePage;
        // #725 (0x44d920 [H]): an Overlay or Alpha movie is drawn in the blended list, else the opaque one.
        dialogs.add(0, full_movie_.alpha() || full_movie_.overlay() ? ui::HudList::Alpha : ui::HudList::Quads, q);
        // ui5 t02 / t12 (legacy docs/re/AUDIO.md §3.4): the movie's caption, with IDC_USE_MOVIE_SUBTITLES on.
        if (menu_.options.audio.subtitles && ui_.fonts)
            if (const std::string_view id = full_movie_.caption(); !id.empty())
                if (const std::u16string* t = ui_.text.find(id))
                    ui::add_movie_caption(dialogs, 1, *ui_.fonts, *canvas, ui::gui_unescape(ui::utf16_to_utf32(*t)),
                                          ui::movie_caption_style(data_.db.constants()));
        draw_text_crawl(dialogs, *canvas);  // Movies.xml Text_Crawl_Name
    }
    // Panels (hero roster, black market, sabotage, corruption, hack) on top of the HUD list; their shells draw at the
    // HUD's ShellModels step.
    const auto gb0 = Clock::now();
    std::vector<ui::HudDrawList> panel_lists;
    const bool battle_hud = screen() == Screen::Battle && battle_view && !opt_.bench_reduced && !cinematic_hides_hud();
    if (galactic || battle_hud) build_panels(panel_lists);
    for (const ui::HudDrawList& pl : panel_lists) merge_lists(hud_list, pl);
    if ((galactic || battle_hud) && !bench_active()) build_encyclopedia(hud_list, *canvas);  // BM2a: no tooltips
    if (!bench_active()) build_story_overlay(hud_list, *canvas);  // story text lines, advisor hint (and the pointers)
    // cinematic letterbox, over the world, under the dialogs; not over the attract demo's battle cam (retail's menu shows none)
    if ((battle_view && screen() != Screen::Menu) || galactic) draw_letterbox(dialogs, *canvas, w, h);
    build_story_fade(dialogs, *canvas, w, h);  // Fade_Screen_In / _Out, Fade_On / _Off (render clock), under the dialogs too
    // OI host: the attract demo world under the menu. GuiManager's backdrop paints an opaque black fill under the
    // MenuBack_overlay quad, which would hide the world: left out while the demo is drawn [port: until engine/ui draws the
    // overlay alone - stretched to the window, straight alpha - over a world, legacy docs/re/MAIN_MENU_BACKGROUND.md §6.4].
    // legacy docs/re/MAIN_MENU_BACKGROUND.md §5 / §6.4: the overlay itself (title wordmark top, LucasArts / Petroglyph logos bottom left;
    // 86 % transparent) stays over the demo for as long as the menu shows: one quad stretched to the window, straight
    // alpha, under the dialogs, without the backdrop's black fill.
    const auto black = [&](uint32_t layer, double alpha) {
        if (alpha <= 0.0) return;
        ui::HudQuad q;
        q.min = canvas->pixel_to_canvas(0.0f, static_cast<float>(h));
        q.max = canvas->pixel_to_canvas(static_cast<float>(w), 0.0f);
        q.color = {0, 0, 0, static_cast<uint8_t>(alpha * 255.0 + 0.5)};
        dialogs.add(layer, ui::HudList::Alpha, q);
    };
    std::string backdrop;
    bool demo_ready = false;
    uint64_t demo_frame = 0;
    if (screen() == Screen::Menu && demo_session()) {
        const auto demo = sim::live_battle_view(session_->battle());
        if (demo) demo_frame = demo->frame();
        demo_ready = demo && camera_ready && present_settled();
        const double cover = driver_.background_alpha(now_s_, demo_ready ? demo_frame : 0);
        // [port] docs/DECISIONS.md "Menu battle transitions": keep the logo above the fade.
        black(0, battle_view && camera_ready ? cover : 1.0);
        backdrop = ui_.gui.backdrop();
        ui_.gui.set_backdrop({});
        if (const ui::GuiImage img = ui_.gui.image(backdrop); img.valid) {
            ui::HudQuad q;
            q.min = {-0.5f * canvas->width, -0.5f * canvas->height};
            q.max = {0.5f * canvas->width, 0.5f * canvas->height};
            q.uv0 = img.uv0;
            q.uv1 = img.uv1;
            q.color = {255, 255, 255, 255};
            q.page = img.page;
            dialogs.add(0, ui::HudList::Alpha, q);
        }
    }
    ui_.gui.build(dialogs, now_s_);
    if (!backdrop.empty()) ui_.gui.set_backdrop(backdrop);
    if (driver_.fading())
        black(ui::kHudLayers - 1, driver_.fade_alpha(now_s_, demo_session(), demo_frame, demo_ready));
    // Playtest QA D1: the end-of-battle hold ends in a fade to black over its last 2 s [port]
    {
        bool end_hold = false;
        uint32_t end_hold_left = 0;
#ifdef ALAMO_GAME_HAVE_CONTROLS
        if (bview_.active()) {
            if (const auto pub = bview_.latest_publication()) {
                if (const auto hc = published_hud_copy(*pub); hc && hc->has_full_data()) {
                    const auto m = hc->meta();
                    end_hold = m.end_hold_active;
                    end_hold_left = m.end_hold_frames_left;
                }
            }
        } else
#endif
        if (const auto hb = sim::live_battle_view(battle()); hb && hb->end_hold_active()) {
            end_hold = true;
            end_hold_left = hb->end_hold_frames_left();
        }
        if (end_hold)
            black(ui::kHudLayers - 1, 1.0f - std::min(static_cast<float>(end_hold_left) / 60.0f, 1.0f));
    }
    info_ui_.dialogs.build_overlay(dialogs);  // data-chart lines over IDC_DATA_CHART_IMAGE
    if (menu_.credits.active() && !menu_.credits.build(dialogs, *ui_.fonts, *canvas, now_s_, &hud_images_)) end_credits();  // ended
    if (auto& prompt = session_ui_.panels.rename; prompt.active()) prompt.build(dialogs, *ui_.fonts, *canvas, now_s_);
    if (!tools_.console.open() && tools_.overlay.visible(now_s_)) {  // the frame-time overlay / capture badge, top layer of the dialogs list (under the cursor)
        if (tools_.overlay.shown()) tools_.overlay.read_ticks();
        tools_.overlay.build(dialogs, *canvas, *ui_.fonts, now_s_, overlay_hud_boxes(*canvas));
    }
#ifdef ALAMO_DEV_TOOLS
    if (tools_.timeline && !tools_.console.open()) {
        if (battle_view && screen() == Screen::Battle) {
            const auto view = ui::make_view(debug_camera, canvas->screen_width, canvas->screen_height);
            draw_debug(tools_.timeline->shapes(view), debug_camera, hud_list, *canvas, *ui_.fonts);
        }
        tools_.timeline->draw(dialogs, *canvas, *ui_.fonts);
    }
    if (battle_view && screen() == Screen::Battle && bview_.debug) {
        if (const auto& pub = bview_.drawn_publication()) {
            const auto* frame = static_cast<const BattleDebugFrame*>(pub->debug_payload.get());
            if (frame && bview_.debug->layers.load().any())
                draw_debug(frame->drawing, debug_camera, hud_list, *canvas, *ui_.fonts);
            if (tools_.inspect && !tools_.console.open()) {
                auto& id = bview_.debug->inspect_id;
                if (!id.load()) {
                    const auto facts = published_scene_facts(*pub);
                    if (facts && !facts->selection.empty()) {
                        id = facts->selection.front();
                    } else if (bench_active()) {
                        // Replays have no mouse. Follow a local ship for the inspection/CRC comparison.
                        for (const auto& o : pub->snapshot->objects) {
                            if (o.owner != bview_.local_player() || !(o.flags & render::kSnapDrawable)) continue;
                            id = o.id;
                            break;
                        }
                    }
                }
                const bool left = tools_.overlay.visible(now_s_) && (tools_.overlay.anchor() == OverlayAnchor::TopRight ||
                                                                   tools_.overlay.anchor() == OverlayAnchor::BottomRight);
                const InspectorPanel pending;
                const auto& panel = frame && frame->inspector.id == id.load() ? frame->inspector : pending;
                draw_inspector(dialogs, *canvas, *ui_.fonts, panel, left);
            }
        }
    }
#endif
    if (tools_.console.open()) draw_console(dialogs, *canvas);
    ui::HudDrawList cursor_list;
    if (!bench_active() && (opt_.visual_log.empty() || opt_.png_dir.empty())) update_cursor(cursor_list);
    if (drawer) drawer->make_resident(gpu_.renderer);
    if (ui_.panel_shells_ok) ui_.panel_drawer.make_resident(gpu_.renderer);
    // Radar event models (tactical HUD only): uploaded the first time a ping names them, drawn at the Models2 step.
    std::span<const ui::HudModelDraw> radar_models;
    if (ui_.radar_models_ok && battle_hud && !galactic) {
        radar_models = ui_.tactical_hud.radar_models();
        std::string merr;
        if (!radar_models.empty() && !ui_.radar_drawer.prepare(gpu_.renderer, radar_models, &merr))
            log::warnf("render", "radar event models: %s", merr.c_str());
        ui_.radar_drawer.make_resident(gpu_.renderer);
    }
    const std::vector<ui::HudModelDraw> story_arrows = std::exchange(info_ui_.story_arrows, {});
    if (!story_arrows.empty()) {
        std::string aerr;
        if (!ui_.story_arrow_drawer.prepare(gpu_.renderer, story_arrows, &aerr)) log::warnf("render", "story arrows: %s", aerr.c_str());
        ui_.story_arrow_drawer.make_resident(gpu_.renderer);
    }
    ft_.gui_build += static_cast<float>(ms_since(gb0));
    ui::HudTarget ht;
    ht.color = slot.color.handle;
    ht.color_view = slot.color.view;
    ht.depth = slot.depth.handle;
    ht.depth_view = slot.depth.view;
    ht.extent = {w, h};
    // Options > Video > Gamma (50 = 1 = identity, t11) is drawn into the swapchain image from the finished frame.
    const float gamma = display_.detail_options && ok ? gamma_value(display_.profile.gamma) : 1.0f;
    ht.before = rhi::ImageState::TransferSrc;
    ht.after = gamma != 1.0f ? rhi::ImageState::ShaderRead : rhi::ImageState::TransferSrc;
    render::DrawStats shell_stats{};
    rhi::GpuPassScope hud_gpu_scope(marks, cmd, "hud");
    if (opt_.hang_gpu && frames_ >= opt_.hang_gpu) {
        rhi::cmd_hang_for_testing(ctx_, cmd);
        opt_.hang_gpu = 0;
    }
    const auto hr0 = Clock::now();
    const bool hud_ok = gpu_.hud.record(
             *f, cmd, ht, *canvas, hud_list, ui_.fonts.get(),
             [&](VkCommandBuffer c, const ui::HudFrameStep& step) {
                 if (step.kind == ui::HudStepKind::Models2 && !radar_models.empty()) {
                     render::DrawStats s3;
                     ui_.radar_drawer.draw(gpu_.renderer, *f, c, *canvas, radar_models, &s3);
                     shell_stats.pending_pipeline += s3.pending_pipeline;
                 }
                 if (step.kind == ui::HudStepKind::Models2 && !story_arrows.empty()) {
                     render::DrawStats s4;
                     ui_.story_arrow_drawer.draw(gpu_.renderer, *f, c, *canvas, story_arrows, &s4, ui::kHudCameraShells);
                     shell_stats.pending_pipeline += s4.pending_pipeline;
                 }
                 if (step.kind == ui::HudStepKind::ShellModels && drawer && shells && layout) {
                     render::DrawStats s1;
                     drawer->draw(gpu_.renderer, *f, c, *canvas, *shells, *layout, step.first, &s1);
                     shell_stats.pending_pipeline += s1.pending_pipeline;
                 }
                 if (step.kind == ui::HudStepKind::ShellModels && ui_.panel_shells_ok && !panel_lists.empty()) {
                     for (ui::HudPanel* p : session_ui_.panels.all())
                         if (p->open()) {
                             render::DrawStats s2;
                             ui_.panel_drawer.draw(gpu_.renderer, *f, c, p->canvas(), ui_.panel_shells, p->layout(), step.first, &s2);
                         }
                 }
             },
             nullptr, &dialogs, controls_.cursor_ok && !bench_active() ? &cursor_list : nullptr);
    ok = hud_ok && ok;
    hud_gpu_scope.close();
    rhi::GpuPassScope present_gpu_scope(marks, cmd, "present");
    ft_.hud_record += static_cast<float>(ms_since(hr0));
    draw_stats_.pending_pipeline += shell_stats.pending_pipeline;
    // Present: the finished frame (world + HUD) into the swapchain image, through gamma in one draw or as a plain blit. It
    // covers the whole image: a 4:3 frame (Widescreen off, game_view_rect) is stretched sideways as retail does.
    rhi::CopyImage shown;
    shown.image = slot.color.handle;
    shown.extent = {w, h};
    shown.format = slot.color.vk_format();
    shown.before = hud_ok ? ht.after : ht.before;
    shown.after = rhi::ImageState::TransferSrc;  // the slot's state between frames
    rhi::CopyImage presented;
    presented.image = sc_.image(image);
    presented.extent = sc_.extent();
    presented.format = sc_.format();
    presented.after = rhi::ImageState::Present;
    const bool gamma_drawn = gpu_.renderer.draw_gamma(*f, cmd, shown, slot.color.view, presented, sc_.view(image), gamma);
    if (!gamma_drawn) rhi::cmd_stretch_rect(fn, cmd, shown, presented, VK_FILTER_LINEAR);  // identity, or a failure (logged)
    present_gpu_scope.close();
    const bool readback = !script_.control.shot_path.empty();  // a PNG of the frame, at its own size
    rhi::RenderTarget shot;  // the PNG's frame through gamma; lives until the wait_idle() below
    VkImage shot_image = slot.color.handle;
    bool shot_ok = true;
    if (readback) {
        if (gamma_drawn) {  // the slot holds the frame as it was before gamma
            shown.before = shown.after;
            rhi::RenderTargetDesc sd;
            sd.color = slot.color.format;
            sd.name = "game.shot";
            shot.init(gpu_.alloc, sd, shown.extent);
            rhi::CopyImage png = shown;
            png.image = shot.color().handle;
            png.before = rhi::ImageState::Undefined;
            png.after = rhi::ImageState::TransferSrc;
            shot_ok = gpu_.renderer.draw_gamma(*f, cmd, shown, slot.color.view, png, shot.color().view, gamma);
            if (shot_ok) shot_image = png.image;
        }
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {w, h, 1};
        fn.vkCmdCopyImageToBuffer(cmd, shot_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, targets_.readback.handle, 1, &copy);
        const VkBufferMemoryBarrier2 hb = rhi::buffer_barrier(targets_.readback.handle, VK_PIPELINE_STAGE_2_COPY_BIT,
                                                              VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
                                                              VK_ACCESS_2_HOST_READ_BIT);
        rhi::cmd_barrier(fn, cmd, {}, std::span<const VkBufferMemoryBarrier2>(&hb, 1));
    }
    VkSemaphoreSubmitInfo waits[2];
    uint32_t nw = 0;
    waits[nw++] = rhi::semaphore_info(f->acquire_semaphore(), 0, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
    if (acq.wait_value) waits[nw++] = rhi::semaphore_info(gpu_.up.timeline(), acq.wait_value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    const VkSemaphoreSubmitInfo signal = rhi::semaphore_info(sc_.render_finished(image), 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    if (bench_active()) bench_gpu_end(cmd);  // "frame" closes (world, HUD, present with gamma, readback)
    else live_gpu_end(cmd);
    whole_frame.close();
    gpu_.crumbs.end_frame(cmd);
    rhi::FrameSubmit fs;
    fs.waits = {waits, nw};
    fs.signals = {&signal, 1};
    const auto sub0 = Clock::now();
    const bool submitted = gpu_.ring.end_frame(*f, fs);
    ft_.submit += static_cast<float>(ms_since(sub0));
    if (!submitted) return false;
    driver_.bench.drawn = true;
    const auto wait1 = Clock::now();
    auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency);
    const int64_t submit_ns = plt ? game::present_latency_now_ns() : 0;
    const uint64_t swapchain_gen = sc_.generation();
    uint64_t present_id = 0;
    const rhi::SwapchainStatus ps = sc_.present(image, &present_id);
    const int64_t present_call_ns = plt ? game::present_latency_now_ns() : 0;
    if (plt && (ps == rhi::SwapchainStatus::Ok || ps == rhi::SwapchainStatus::Suboptimal)) {
        const auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay);
        uint64_t pub_tick = 0;
        if (bview_.active()) {
            if (const auto pub = bview_.latest_publication()) {
                pub_tick = pub->timing.tick;
                if (pub->timing.completed_ns > 0)
                    plt->record_tick_published(pub_tick, static_cast<int64_t>(pub->timing.completed_ns));
            }
        } else {
            pub_tick = tb ? tb->current_frame() : 0;
        }
        const bool wait2 = sc_.present_wait2_active() && present_id != 0;
        const game::PresentedMotion motion{bench_active() ? bench_measuring() : in_gameplay() && !pause_requested_now() && tools_.overlay.counting(),
                                           ft_.drawn_tick, static_cast<double>(ft_.drawn_period_ms)};
        plt->record_frame_presented(ft_.frame_index, swapchain_gen, present_id, pub_tick, submit_ns, present_call_ns, wait2, motion);
    }
    const float pres_ms = static_cast<float>(ms_since(wait1));
    ft_.wait_present += pres_ms;
    ft_.wait += pres_ms;
    if (rhi::swapchain_failed(ps)) {
        gpu_.ring.wait_idle();  // `shot` goes with this frame
        return false;
    }
    if (ps == rhi::SwapchainStatus::OutOfDate || ps == rhi::SwapchainStatus::Suboptimal || as == rhi::SwapchainStatus::Suboptimal) {
        if (bench_live_battle() && bench_measuring()) bench_fail(std::string("swapchain changed during ") + bench_live_label() + " measurement");
        gpu_.ring.wait_idle();
        if (plt) plt->pause_for_swapchain_change();
        sc_.recreate(win_.width(), win_.height());
    }
    if (readback) {
        const auto wait2 = Clock::now();
        if (!gpu_.ring.wait_idle()) return false;
        ft_.wait += static_cast<float>(ms_since(wait2));
        gpu_.alloc.invalidate(targets_.readback.alloc);
        const auto* px = static_cast<const uint8_t*>(targets_.readback.mapped());
        std::vector<uint8_t> rgba(px, px + static_cast<size_t>(w) * h * 4);
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
        const bool wrote = shot_ok && render::write_png_rgba(script_.control.shot_path, w, h, rgba);
        std::printf("%s %s (%s: %u draws, %u instances)\n", wrote ? "wrote" : "FAILED", script_.control.shot_path.c_str(), screen_name(screen()), draw_stats_.draws,
                    draw_stats_.instances);
        if (!wrote) script_.control.smoke_ok = false;
        script_.control.shot_path.clear();
        script_.control.shot_done = true;
    }
    return ok;
}

// ------------------------------------------------------------------------------------------------ frame
void App::frame() {
    {  // the previous frame's phase times, closed at this frame's start (frame cap and window pump included)
        const Clock::time_point start = Clock::now();
        const int64_t now_ns = profile::now_ns();
        if (frame_t0_ != Clock::time_point{}) {
            ft_.end_ns = std::max(now_ns, ft_.start_ns);
            ft_.frame = static_cast<float>(std::chrono::duration<double, std::milli>(start - frame_t0_).count());
            tools_.overlay.add_frame(ft_);
            if (bench_active()) bench_sample(ft_);  // BM2a: the frame just closed, when it was a measured one
        }
        ft_ = {};
        ft_.frame_index = frames_;
        ft_.start_ns = now_ns;
        frame_t0_ = start;
    }
    // Scripted runs are frame-driven (30 frames per presentation second): camera smoothing, double-tap windows and
    // pop-up delays then advance identically on every machine, so the recorded command stream is machine independent.
    // BM2a: a fixed-frames benchmark runs on its counted frames (FixedFrameClock::seconds), a real-time one on the wall clock.
    const double now = bench_active() ? bench_now() : script_.empty() ? ms_since(t0_) / 1000.0 : static_cast<double>(frames_) / 30.0;
    dt_ = static_cast<float>(std::clamp(now - now_s_, 0.0, 0.1));
    now_s_ = now;
    run_pending_menu_action();  // #318 t03: last frame's campaign start / save load, now that its frame was shown
    if (win_.take_activation_changed()) on_activation_changed();  // [port] alt-tab out of / back into Fullscreen
    if (win_.take_resized() && win_.width() > 0 && win_.height() > 0) {
        if (bench_live_battle() && bench_measuring()) bench_fail(std::string("window resized during ") + bench_live_label() + " measurement");
        gpu_.ring.wait_idle();
        if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency)) plt->pause_for_swapchain_change();
        sc_.recreate(win_.width(), win_.height());
        rebuild_targets();
    }
    // 1. Input (script frames replace the window in smoke runs).
    auto input0 = Clock::now();
    ui::InputFrame raw;
    if (!script_.empty()) {
        raw = idle_frame();
        if (!script_.done()) {
            const auto& name = script_.name();
            const auto result = script_.step(*this, raw);
            if (result == SmokeDriver::Result::Completed) {
                std::printf("script: %s done (frame %" PRIu64 ", %s, tick %" PRIu64 ")\n", name.c_str(), frames_, screen_name(screen()),
                            session_ ? session_->host().frame() : 0);
                std::fflush(stdout);  // a killed or stuck run still shows how far it came
            } else if (script_.step_frames() % 1800 == 0) {
                std::printf("script: still on '%s' (frame %" PRIu64 ", %u frames in)\n", name.c_str(), frames_, script_.step_frames());
                std::fflush(stdout);
            }
            if (result == SmokeDriver::Result::Timeout) {
                std::string dialogs;
                for (const auto& n : ui_.gui.open_names()) dialogs += " " + n;
                log::errorf("script", "step '%s' timed out (%s); dialogs:%s", name.c_str(), screen_name(screen()), dialogs.c_str());
                flow_.on(ScreenEvent::Quit);
                return;
            }
        }
        (void)ui::capture_input(win_, now_s_, dt_);  // consume the window's edges
    } else if (bench_active()) {  // BM2a: no player input - the idle frame (cursor parked, not inside: no edge scroll)
        raw = idle_frame();
        // #160: Escape cancels a run the player can see (the menu's benchmark child); the key goes no further.
        if (ui::capture_input(win_, now_s_, dt_).keys_pressed.test(ui::vk::kEscape) && !opt_.hidden) bench_cancel();
    } else {
        raw = ui::capture_input(win_, now_s_, dt_);
        // A 4:3 frame stretched across the window: the mouse in frame pixels.
        if (const GameViewRect v = view(); v.width != win_.width() && win_.width() > 0) {
            const int64_t x = static_cast<int64_t>(raw.mouse_x) * v.width / win_.width();
            raw.mouse_x = static_cast<int32_t>(std::clamp<int64_t>(x, 0, static_cast<int64_t>(v.width) - 1));
        }
    }
    std::u32string typed = printable(win_.take_text());
    if (bench_active()) typed.clear();
    if (opt_.developer && live_input()) tools_.console.input(raw, typed);
#ifdef ALAMO_DEV_TOOLS
    if (tools_.timeline) {
        timeline_input(raw);
        if (screen() == Screen::Quit) return;
    }
#endif
    if (raw.keys_pressed.test(kVkF11)) {  // F11 toggles the frame-time overlay, Shift+F11 a live capture window; Ctrl+F11 moves the overlay
        const auto f11_0 = Clock::now();
        const bool shift = raw.keys_down.test(ui::vk::kShift) || raw.keys_down.test(0xA0) || raw.keys_down.test(0xA1);
        const bool ctrl = raw.keys_down.test(ui::vk::kControl);
        if (shift && !bench_active()) toggle_profile_capture();
        else if (ctrl && !bench_active()) move_overlay();
        else tools_.overlay.set_shown(!tools_.overlay.shown(), opt_.profile);
        raw.keys_pressed.set(kVkF11, false);
        raw.keys_down.set(kVkF11, false);
        input0 += (Clock::now() - f11_0);  // exclude profiler capture write I/O from gameplay input timing
    }
    cinematic_input(raw);  // the cinematic controller takes the mouse first (legacy docs/re/TSW_PLANET_DESTROY.md §11.2)
    // [port: Gabriel] The fleet / ship rename prompt takes the keyboard while open (typed text, Backspace, Enter, Esc): no
    // key reaches the camera, the hotkeys, the dialogs or the pause menu. It closes when its screen does (galactic for
    // fleets and ships, the battle for a fleet group, #176).
    auto& prompt = session_ui_.panels.rename;
    if (prompt.active()) {
        if (screen() != (prompt.fleet_group() ? Screen::Battle : Screen::Galactic) || (!session_ && !dedicated_live()) ||
            ui_.gui.has_focus()) {  // #2068 a dedicated session's prompt stays open
            prompt.close();
        } else {
            const ui::RenamePrompt::Result r =
                prompt.update(typed, raw.keys_pressed.test(ui::vk::kBack), raw.keys_pressed.test(ui::vk::kReturn),
                               raw.keys_pressed.test(ui::vk::kEscape));
            if (r == ui::RenamePrompt::Result::Submit && prompt.fleet_group()) {
                submit(commands::fleet_order::rename(static_cast<uint16_t>(prompt.object()), prompt.utf8()), false);
            } else if (r == ui::RenamePrompt::Result::Submit) {
                const std::string raw_name = prompt.utf8();
                const uint32_t object = prompt.object();
                std::string name;
                const bool have_name = commands::normalize_object_name(raw_name, name);
                submit_correlated(commands::rename_object_event(object, raw_name), false, std::nullopt,
                                  have_name ? object : 0u, have_name ? std::move(name) : std::string());
            }
            typed.clear();
            raw.keys_pressed = {};
            raw.keys_down = {};
        }
    }
    // 2. Routing: overlay -> dialogs -> HUD -> world.
    ui::RouteHooks hooks;
    hooks.dialog_hit = [this](int32_t x, int32_t y) { return ui_.gui.hit(x, y); };
    hooks.dialog_focus = [this] { return ui_.gui.has_focus(); };
    // A running targeted-ability pick (not under a dialog or the pause menu) takes the presses before dialogs and the HUD.
    hooks.targeting_active = [this] { return screen() == Screen::Battle && session_ui_.battle.targeting.picks().is(game::WorldPick::Ability) && !menu_.paused && !ui_.gui.has_focus(); };
    // HUD hit test: open panels first, then the galactic / tactical HUD (hud_panels.hpp host wiring).
    auto panel_hit = [this](int32_t x, int32_t y) {
        for (ui::HudPanel* p : session_ui_.panels.all())
            if (p->open())
                if (const int32_t c = p->hit_test(x, y); c >= 0) return c;
        return -1;
    };
    if (screen() == Screen::Galactic)
        hooks.hud_hit = [this, panel_hit](int32_t x, int32_t y) {
            if (const int32_t c = panel_hit(x, y); c >= 0) return c;
            return ui_.galactic_hud.hit_test(x, y);
        };
    if (screen() == Screen::Galactic)  // right presses on the planet fleet / land-forces buttons reach the planet picking
        hooks.hud_takes = [this, panel_hit](int32_t c, ui::Button b) {
            if (panel_hit(controls_.world.mouse_x(), controls_.world.mouse_y()) >= 0) return true;  // an open panel's component
            return ui_.galactic_hud.takes_button(c, b);
        };
    else if (screen() == Screen::Battle) {
        hooks.hud_hit = [this, panel_hit](int32_t x, int32_t y) {
            const int32_t c = panel_hit(x, y);
            return c >= 0 ? c : ui_.tactical_hud.hit_test(x, y);
        };
        // Note: WorldPick::Ability is already guarded by hooks.targeting_active in InputRouter; allow LMB + RMB chord orbit
        // during click-to-place picks (reinforcements, beacons, strikes) so players can orbit while choosing a drop point
        // without accidentally dropping or cancelling (chord promotion suppresses both buttons' clicks).
        hooks.chord_orbit_enabled = bview_.active() && bview_.camera().tactical360() && bview_.camera().tuning().chord_orbit &&
                                    !menu_.paused && !ui_.gui.has_focus() && !cinematic_hides_hud() && !story_.linked().input_blocked() &&
                                    !session_ui_.presenter.controls_locked();
        hooks.chord_first_eligible = [this](ui::Button b) { return !controls_.world.button(b).in_double_press; };
    }
    controls_.route(raw, hooks);
#ifdef ALAMO_DEV_TOOLS
    if ((tools_.inspect || tools_.timeline) && live_input() && screen() == Screen::Battle && !menu_.paused && !ui_.gui.has_focus() &&
        !session_ui_.battle.targeting.picks().any() && take_inspector_click(controls_.routed.world) && !tools_.console.open()) {
        const auto& pub = bview_.drawn_publication();
        if (const auto pick = pub ? published_pick_view(*pub) : nullptr) {
            const auto w = targets_.width, h = targets_.height;
            const auto camera = ui::make_view(bview_.camera_params(w, h), w, h);
            const auto poses = displayed_poses_from_objects(bview_.frame().objects);
            if (const auto hit = pick_displayed_world(*pick, poses, camera, ui::pixel_ray(camera, raw.mouse_x, raw.mouse_y))) {
                if (tools_.timeline) tools_.timeline->select(static_cast<int32_t>(hit->id));
                bview_.debug->inspect_id = static_cast<objects::ObjectId>(hit->id);
            }
        }
    }
#endif
    // #426 (docs/re/CREDITS_ROLL.md, key handler 0x61fe0 [H]): Esc or Space skips the roll, and other keys do nothing.
    // [port] a click skips it too; retail's mouse path was not traced.
    if (menu_.credits.active() && (controls_.world.button(ui::Button::Left).click || controls_.world.button(ui::Button::Right).click ||
                              controls_.world.key_pressed(ui::vk::kEscape) || controls_.world.key_pressed(ui::vk::kSpace)))
        end_credits();
    ui_.gui.update(raw, controls_.routed, now_s_, controls_.gui_events, typed);
    std::vector<ui::MenuAction> acts;
    ui_.front.update(controls_.gui_events, raw, acts);
    handle_menu_actions(acts);
    {
        std::optional<game::SaveEligibilityResult> elig;
        if (menu_.saves.async_ops) elig = menu_.saves.async_ops->poll_eligibility();
        if (auto* live = game::live_session_host_ptr(session_ui_.live_sim); !elig && live && !session_)
            elig = live->poll_save_eligibility();  // #2041: the dedicated owner's probe
        if (elig && !elig->cancelled && elig->session_generation == session_ui_.admission.session_generation) {
            ui::SaveEligibilityStatus status;
            status.state = elig->allowed ? ui::SaveEligibility::Allowed : ui::SaveEligibility::Blocked;
            if (!elig->allowed) status.text = port_text(ui::utf8_to_utf32(elig->blocker_reason));
            status.dialog_instance = elig->dialog_instance;
            ui_.front.set_save_eligibility(std::move(status));
        }
    }
    // Give menu actions priority over loading the next background.
    const bool started_demo = attract_step(raw);
    poll_mod_check(mods_, ui_.front, ui_.text.language);  // a finished mod load report goes to the picker
    {  // in-game screens: battle end, retreat, planet info, buy units, story, holocron (P4)
        std::vector<ui::ScreenAction> sacts;
        std::vector<commands::EventData> scmds;
        info_ui_.screens.update(controls_.gui_events, sacts, scmds);
        info_ui_.dialogs.update(controls_.gui_events, sacts);
        handle_screen_actions(sacts);
        for (commands::EventData& e : scmds) submit(std::move(e));  // e.g. the confirmed Retreat
    }
    if (ui_.load.is_open()) {
        std::vector<ui::LoadScreenEvent> lev;
        ui_.load.update(controls_.gui_events, lev);
        for (const ui::LoadScreenEvent& e : lev)
            if (e.kind == ui::LoadScreenEvent::Kind::Begin && session_ui_.transition.load_begin(*this)) {
                const auto* live = session_ ? nullptr : game::live_session_host_ptr(session_ui_.live_sim);
                // #1490: play the letterboxed space battle entry fly-in before revealing the tactical HUD
                // (when In_Game_Cinematics is on and not suppressed by a linked story battle).
                const auto b = sim::live_battle_view(battle());
                const auto entered = live ? live->battle_enter() : std::nullopt;
                const bool linked_battle = entered ? entered->linked : b && b->battle_request()->linked;
                if (camera_.enabled && bview_.space() && !linked_battle && !story_hides_hud()) {
                    objects::ObjectId ship = objects::kNoObjectId;
                    if (b && session_->spec().kind == game::SessionKind::Campaign && b->battle_request()->info.attacker == local_player()) {
                        for (size_t i = 0; i < b->combat_unit_count(); ++i) {
                            const auto id = b->combat_unit_at(i);
                            if (b->combat_owner(id) != local_player()) continue;
                            const auto mover = b->movement(id);
                            if (!mover || mover->max_speed <= 0.0f || mover->locomotor == tactical::movement::LocomotorKind::Fighter) continue;
                            ship = id;
                            break;
                        }
                    }
                    cine().begin_entry(bview_.camera(), ship);
                }
            }
    } else if (screen() == Screen::BattleLoad && !session_ui_.transition.pending() && (!bview_.active() || bview_.load_progress() >= 1.0f)) {
        (void)session_ui_.transition.load_begin(*this);  // #2286: a running battle's save has no load screen and no Begin
    }
    controls_.update_world(session_ui_.presenter.controls_locked() &&
                           (screen() == Screen::Galactic || screen() == Screen::Battle) && !ui_.gui.has_focus());
    if (screen() == Screen::Movie) movie_step();
    // bkc1 t01 (BKC1_RE_ANSWERS Q1 step 2): an in-game full-screen Bink takes the key first: Esc or Space stops it
    // unless the movie is Cannot_Skip, and neither the pause menu nor Story_Handle_Esc sees that Esc.
    auto* live_host = game::live_session_host_ptr(session_ui_.live_sim);
    const bool has_session = session_ != nullptr || live_host != nullptr;
    const bool movie_key = has_session && !menu_.paused && screen() != Screen::Movie && full_movie_.playing() &&
                           (controls_.world.key_pressed(ui::vk::kEscape) || controls_.world.key_pressed(ui::vk::kSpace));
    if (movie_key && !full_movie_.cannot_skip()) {
        session_ui_.story_ui.movie_done(full_movie_.name());  // as a movie that ends by itself (STORY_MOVIE_DONE)
        full_movie_.stop(audio_);
        next_end_movie();  // #725 the campaign-end chain goes on
    }
    if (!movie_key && has_session && !menu_.paused && (screen() == Screen::Galactic || screen() == Screen::Battle) && controls_.routed.keys_to_world &&
        controls_.world.key_pressed(ui::vk::kEscape) && script_.empty() &&
        !(screen() == Screen::Battle && session_ui_.battle.targeting.picks().escape_goes_to_pick())) {
        // bkc1 t01 (BKC1_RE_ANSWERS Q1): with the story's cinematic camera on, Esc goes to the plots' Story_Handle_Esc
        // and consumes the key (no pause menu); otherwise it opens the pause menu.
        bool handled_by_story = false;
        if (!session_ui_.story_feedback().replay_active()) {
            if (session_) {
                handled_by_story = session_->story_esc();
            } else if (live_host && session_ui_.live_story.state.esc_goes_to_story) {
                const uint64_t origin_tick = (screen() == Screen::Battle && bview_.active())
                                                 ? published_battle_tick()
                                                 : (gview_.latest_snapshot() ? gview_.latest_snapshot()->tick : 0);
                const auto rec = session_ui_.story_feedback().submit_story_esc(
                    session_ui_.admission.session_generation, live_host->mode_instance(), origin_tick,
                    game::kNoStoryOpKey, session_ui_.admission.queue());
                if (rec.submitted()) {
                    live_host->wake_controls();
                    handled_by_story = true;
                }
            }
        }
        if (!handled_by_story) {
            menu_.paused = true;  // (Esc during a targeted-ability / reinforcement / bombing-run / beacon pick only cancels the pick: battle_input)
            ui_.front.show_pause_menu();
        }
    }
    // legacy docs/re/MAIN_LOOP.md §1.5: the pause menu and the full-screen dialogs it opens (options and their pages, save / load, quit
    // confirm) set the tactical pause in single player - no ticks while any of them is open, whatever opened it.
    if (has_session && !demo_session() && (screen() == Screen::Galactic || screen() == Screen::Battle) && menu_dialog_open()) menu_.paused = true;
    if (menu_.paused && !menu_dialog_open()) menu_.paused = false;
    if (menu_.paused || ui_.gui.has_focus()) {
        session_ui_.battle.targeting.pause();  // an ability pick does not outlive the pause menu / a dialog
        if (bview_.active()) bview_.camera().cancel_drag();  // release orbit/roll drag & cursor lock immediately
        // 0x1c1570 [H]: every dialog that opens ends the command bar's drag (0x37840 -> 0x2e7780) with no drop (#2220).
        ui_.galactic_hud.cancel_drag();
        gview_.set_drag_lines({});
    }
    // #2035: the dedicated SimOwner answered last frame's gameplay feedback (story_ui_step's clicks, planet selections,
    // movie / speech ends) after this thread reconciled. Take those replies before input submits player orders.
    if (!session_ && game::live_session_host_ptr(session_ui_.live_sim)) drain_and_reconcile_admission();
    bool gameplay_input = has_session && !menu_.paused;
#ifdef ALAMO_DEV_TOOLS
    if (tools_.timeline) {
        gameplay_input = false;
        if (live_input() && !tools_.console.open()) {
            if (screen() == Screen::Battle) bview_.camera().update(controls_.world, ui_.bindings, dt_);
            if (screen() == Screen::Galactic) {
                gview_.camera().update(controls_.world, ui_.bindings, dt_);
                gview_.camera().step(dt_);
            }
        }
    }
#endif
    if (gameplay_input) {
        if (screen() == Screen::Galactic) galactic_input();
        else if (screen() == Screen::Battle) battle_input();
    }
    // Sync Win32 cursor lock for Tactical 360 orbit / roll dragging; always release on pause, dialogs, focus loss, or screen change.
    const bool want_cursor_lock = live_input() && win_.app_active() && screen() == Screen::Battle && has_session && !menu_.paused &&
                                  !ui_.gui.has_focus() && !cinematic_hides_cursor() && bview_.active() &&
                                  bview_.camera().wants_cursor_lock();
    win_.set_cursor_locked(want_cursor_lock);
    ft_.input = static_cast<float>(ms_since(input0));
    // 3. Sim, then the story's presentation ops (movies, audio) of the ticks just run; Lua movies advance.
    motion_.begin_frame(Clock::now());
    session_ui_.transition.start_pending(*this);  // the load screen is already up
    game::StoryOverlay::Frame story_frame_ops;
    story_frame_ops.simulation = [this, started_demo] {
        {
            const profile::WorkloadScope sim_workload(profile::Workload::Simulation);
            const auto sim0 = Clock::now();
            if (!started_demo || !demo_session()) step_sim();
            ft_.sim = static_cast<float>(ms_since(sim0));
        }
        cinematic_step();  // shot clock from the tactical frame, timer end, letterbox slide
        if (screen() == Screen::Menu && demo_session()) {
            // Live restarts go through attract_step. Scripts bypass the wall-time cycle.
            if ((!script_.empty() || bench_active()) && session_->skirmish_over() && !start_attract_map()) stop_attract();
            else demo_camera();
        }
    };
    story_frame_ops.presentation = [this] { if (!bench_live_battle()) lua_presentation(); };
    story_frame_ops.linked = [this] { return bench_live_battle() ? std::optional<game::StoryOverlay::Link>{} : story_link(); };
    story_frame_ops.rewards = [this] {
        if (bench_live_battle()) return;
        hologram_step();  // #331 the corruption talking head, every galactic frame
        story_reward_step();
        write_dedicated_save();
    };
    story_frame_ops.scene = [this] { return bench_live_battle() ? game::StoryOverlay::Scene{} : story_scene(); };
    story_frame_ops.movies = [this] {
        if (screen() == Screen::Galactic && (session_ || game::live_session_host_ptr(session_ui_.live_sim))) galactic_screens();
        if (bench_active()) bench_autopilot();  // BM2a: battle prompts, load screens, battle-end and story dialogs, movies
        if (screen() != Screen::Movie) {
            if (full_movie_.playing() && !full_movie_.update(dt_, gpu_.hud, kMoviePage)) {
                if (menu_.credits_movie && full_movie_.name() == "Credits") {  // #426: the looped Credits movie failed mid-roll
                    menu_.credits_movie = false;
                    menu_.credits.set_black_backdrop(true);
                } else {
                    session_ui_.story_ui.movie_done(full_movie_.name());  // L1/S4 wave 1: STORY_MOVIE_DONE (an in-game full-screen movie ended)
                }
                full_movie_.stop(audio_);
                next_end_movie();  // #725 the campaign-end chain goes on
            }
            if (advisor_movie_.playing()) {
                const uint16_t page = advisor_.image_page(kAdvisorPage);
                advisor_movie_.update(dt_, gpu_.hud, page);
                if (page != kAdvisorPage && advisor_movie_.has_frame()) ui_.pages.set_loaded(page, advisor_movie_.width(), advisor_movie_.height());
            }
        }
    };
    story_frame_ops.notifications = [this] { if (!bench_live_battle()) story_ui_step(); };
    const void* story_token = session_ ? static_cast<const void*>(session_.get()) : static_cast<const void*>(live_host);
    const auto story0 = Clock::now();
    story_.step({now_s_, ui_.gui.has_focus(), static_cast<StoryPlayback::Screen>(screen()), totals_.battles, story_token},
                session_ui_.playback, session_ui_.presenter, session_ui_.transition, story_frame_ops);
    ft_.story = std::max(0.0f, static_cast<float>(ms_since(story0)) - ft_.sim);
    // 4. Render, 5. audio (listener from the camera).
    if (screen() == Screen::Quit) return;
#ifdef ALAMO_DEV_TOOLS
    if (tools_.timeline && !opt_.png_dir.empty() && frames_ + 1 == static_cast<uint64_t>(opt_.frames))
        script_.control.shot_path = opt_.png_dir + "/visual_log.png";
#endif
    // BM2a: a PNG of every Nth counted frame (named by its index; an unsettled frame is drawn again under the same name).
    if (bench_measuring() && opt_.bench.png_every && script_.control.shot_path.empty()) {
        const uint64_t idx = bench_fixed() ? driver_.bench.clock.frames() : static_cast<uint64_t>(driver_.bench.frame_ms.size());
        if (idx % opt_.bench.png_every == 0) {
            char name[64];
            std::snprintf(name, sizeof name, "/bench_%06" PRIu64 ".png", idx);
            script_.control.shot_path = opt_.bench.png_dir + name;
        }
    }
    // Decision B / #1924: Enforce zero live session reads across the entire presentation + HUD + audio + notices +
    // diagnostics section of full space replays via GameSession::ScopedPresentationGuard.
    const bool guard_pres = bench_live_battle() && bview_.active() && screen() == Screen::Battle;
    std::optional<game::GameSession::ScopedPresentationGuard> pres_guard;
    if (guard_pres) {
        pres_guard.emplace();
        consume_published_battle_streams();
        bench_maybe_hold_present();
        bench_probe_local_click();
    } else if (!session_ && bview_.active() && screen() == Screen::Battle) {
        consume_published_battle_streams();
    }
    const auto render0 = Clock::now();
    if (!guard_pres) {
        if (session_) session_ui_.panels.expire_renames(session_->host().frame());
        else if (game::live_session_host_ptr(session_ui_.live_sim))  // #2045: the owner's published galactic tick
            session_ui_.panels.expire_renames(session_ui_.live_story.state.host_frame);
    }
    const bool rendered = render_frame();
    ft_.render = static_cast<float>(ms_since(render0));
    if (!rendered && ctx_.device_lost()) return;  // #1961: App::run ends the game
    if (!rendered) {
        log::errorf("render", "render failed");
        script_.control.smoke_ok = false;
        flow_.on(ScreenEvent::Quit);
        return;
    }
    end_load_intro_frame();
    if (bench_active()) bench_frame_end();
    if (!opt_.bench_reduced) {
        const auto audio0 = Clock::now();
        const bool cinematic = presentation_cinematic() || cine().shot.active();  // OI host: Lua / TSW cinematic camera -> listener rules
        const bool fog_skip = presentation_cinematic();  // #327 t01: the Lua camera (state 4) only, not the TSW shot (state 3)
        if (screen() == Screen::Galactic) {
            const ui::CameraParams cp = gview_.camera_params(targets_.width, targets_.height);
            audio_.set_listener({cp.eye.x, cp.eye.y, cp.eye.z}, {cp.target.x, cp.target.y, cp.target.z}, cinematic, fog_skip);
        } else if ((screen() == Screen::Battle || (screen() == Screen::Menu && demo_session())) && bview_.active()) {
            ui::CameraParams cp = bview_.camera_params(targets_.width, targets_.height);
            cinematic_camera(cp);
            audio_.set_listener({cp.eye.x, cp.eye.y, cp.eye.z}, {cp.target.x, cp.target.y, cp.target.z}, cinematic, fog_skip);
        }
        audio_flags();  // OI host: modal / GUI-only / attract
        if (!bench_live_battle()) story_lua_log();
        audio_.set_app_active(win_.app_active() || !live_input());
        audio_.update(bench_active() ? (driver_.bench.ticked ? 1.0f / 30.0f : 0.0f) : dt_);
        ft_.audio = static_cast<float>(ms_since(audio0));
    }
    if (bench_active() && session_ && !demo_session()) {
        for (const std::string& e : audio_.take_speech_done()) {
            session_ui_.story_ui.speech_done(e);
            intro_movie_speech_done(e);
        }
        for (const sim::StoryUiNotification& n : session_ui_.story_ui.take()) driver_.bench.story_pending.push_back(n);
    }
    // Stamp frame-end mode and scene / streaming counters for per-mode reports and hitch diagnostics.
    ft_.mode = current_profile_mode();
    const auto* tb_frame = threaded_bench_ptr(driver_.bench.threaded_replay);
    if (bview_.active()) {
        ft_.sim_tick = published_battle_tick();
    } else {
        ft_.sim_tick = session_ ? session_->host().frame() : (tb_frame ? tb_frame->current_frame() : 0);
        if (!session_ && !tb_frame && game::live_session_host_ptr(session_ui_.live_sim))
            ft_.sim_tick = session_ui_.live_story.state.host_frame;  // #2041: the dedicated owner's galactic tick
    }
    if (bench_measuring() && opt_.bench_ctrl.present_delay_ms > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(opt_.bench_ctrl.present_delay_ms));
    }
    if (bview_.active()) {
        if (const auto pub = bview_.latest_publication()) ft_.pub_completed_ns = pub->timing.completed_ns;
    }
    ft_.draws = draw_stats_.draws;
    ft_.draw_calls = draw_stats_.draw_calls;
    ft_.instanced_calls = draw_stats_.instanced_calls;
    ft_.hook_interleaved = draw_stats_.hook_interleaved;
    ft_.instances = draw_stats_.instances;
    ft_.pending_pso = draw_stats_.pending_pipeline + draw_stats_.translation_pending + draw_stats_.post_pending;
    ft_.settled = present_settled();
    if (screen() == Screen::SessionLoad || screen() == Screen::BattleLoad || ui_.load.is_open()) ft_.loading = true;
    if (ft_.mode == profile::Mode::Galactic) {
        const ProfileSceneStats ps = gview_.profile_stats();
        ft_.units = ps.units;
        ft_.particles = ps.particles;
        ft_.pending_assets = ps.pending_assets;
    } else if (ft_.mode == profile::Mode::SpaceBattle || ft_.mode == profile::Mode::LandBattle) {
        const ProfileSceneStats ps = bview_.profile_stats();
        ft_.units = ps.units;
        ft_.particles = ps.particles;
        ft_.pending_assets = ps.pending_assets;
    }
    ++frames_;
    if (frames_ % 60 == 0 && !opt_.hidden) {
        char title[256];
        std::snprintf(title, sizeof title, "Alamo - %s - tick %" PRIu64 ", %u draws", screen_name(screen()), ft_.sim_tick,
                      draw_stats_.draws);
        win_.set_title(title);
    }
}

uint64_t App::published_battle_tick() const {
    if (bview_.active()) {
        if (const auto pub = bview_.latest_publication()) return pub->timing.tick;
    }
    if (const auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay)) return tb->current_frame();
    return 0;
}

// ------------------------------------------------------------------------------------------------ presentation on/off check
bool App::crc_check() {
    auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay);
    if (!session_ && !tb) {
        // #2045: --sim-thread dedicated records no command stream to replay (start_session keeps smoke and bench runs,
        // the only callers, on the inline session or the threaded bench), so it has no presentation-off log to compare.
        const bool dedicated = game::live_session_host_ptr(session_ui_.live_sim) != nullptr;
        log::errorf("replay", "crc check: %s", dedicated ? "the dedicated sim thread records no command stream" : "no session");
        return false;
    }
    if (session_) session_->host().capture_crc_now();  // both logs end with the current tick (checkpoint cadence)
    const CrcLog& on = tb ? tb->owner().crc_log() : session_->host().crc_log();
    const uint64_t ticks = tb ? tb->owner().ticks_completed() : session_->ticks();
    CrcLog off;
    if (tb || session_->loaded()) {  // N1 / t09: the same save loaded again, then the stream recorded after the load
        jobs::JobSystem js(jobs::JobSystemConfig{opt_.workers});
        std::string err;
        const std::string& save_path = tb ? opt_.bench.save : menu_.saves.loaded_path;
        std::unique_ptr<GameSession> replay =
            load_game(data_, js, save_path, &err, &recording_, nullptr, nullptr, false, nullptr, ui_.story_text_lookup());
        if (!replay) {
            log::errorf("replay", "%s", err.c_str());
            return false;
        }
        if (opt_.crc_every > 0) replay->host().set_crc_cadence(opt_.crc_every);
        if (replay->pause_requested()) replay->set_paused(false);
        for (uint64_t i = 0; i < ticks; ++i) replay->tick();
        replay->host().capture_crc_now();
        off = replay->host().crc_log();
    } else {
        jobs::JobSystem js(jobs::JobSystemConfig{opt_.workers});
        GameSession replay(data_, js, session_->spec(), ui_.story_text_lookup());
        std::vector<std::string> diag;
        if (!replay.start(&diag, &recording_, nullptr)) {
            for (const std::string& d : diag) log::errorf("replay", "%s", d.c_str());
            return false;
        }
        for (uint64_t i = 0; i < ticks; ++i) replay.tick();
        replay.host().capture_crc_now();
        off = replay.host().crc_log();
    }
    if (!opt_.png_dir.empty() && !opt_.smoke.empty()) {  // the run's CRC log and command stream, for cross-build comparisons
        std::string e;
        const std::string base = opt_.png_dir + "/game_smoke_" + opt_.smoke;
        if (!on.save(base + ".crc", &e) || !recording_.save(base + ".rec", &e)) log::errorf("replay", "crc / recording save: %s", e.c_str());
    }
    const CrcDivergence d = first_divergence(on, off);
    std::printf("presentation on vs off (replay of %zu recorded batches): %zu vs %zu records, final %016" PRIx64 " vs %016" PRIx64 ": %s\n",
                recording_.batches.size(), on.records.size(), off.records.size(), final_crc(on), final_crc(off), d.message.c_str());
    return !d.diverged && on.records.size() == off.records.size() && !on.records.empty();
}

}  // namespace alamo_game_app
