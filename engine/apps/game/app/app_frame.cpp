// alamo_game App: render, frame and the presentation on/off check (split from game_main.cpp).
#include "game_app.hpp"

namespace alamo_game_app {

namespace {

// A targeting overlay blob as the battle view draws it.
std::optional<render::JamBlob> jam_blob(const std::optional<game::TargetBlob>& t) {
    if (!t) return std::nullopt;
    render::JamBlob b;
    b.center = {t->center.x, t->center.y, t->center.z};
    b.half_size = t->half_size;
    b.material = t->material;
    for (int i = 0; i < 4; ++i) b.color[i] = t->color[i];
    return b;
}

}  // namespace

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
    ui_.resize(v.width, v.height, ui_scale_);
    // The side panels (hero / market / slice / sabotage / corruption / hack) follow the same canvas; their shells re-anchor.
    const float s = static_cast<float>(ui_scale_) / 100.0f;
    for (ui::HudPanel* p : panels()) {
        p->set_ui_scale(s);
        p->resize(v.width, v.height);
        if (panel_shells_ok_) panel_shells_.apply(p->layout());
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

bool App::render_frame() {
    bench_.drawn = false;  // BM2a: set once this frame is submitted
    if (!sc_.valid() || win_.minimized()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        return true;
    }
    if (bview_.active()) bview_.pre_frame();  // fog uploads before this frame's acquire barriers
    const auto wait0 = Clock::now();
    rhi::Frame* f = gpu_.ring.begin_frame();
    if (!f) return false;
    uint32_t image = 0;
    const rhi::SwapchainStatus as = sc_.acquire(f->acquire_semaphore(), image);
    ft_.wait += static_cast<float>(ms_since(wait0));
    if (as == rhi::SwapchainStatus::OutOfDate || as == rhi::SwapchainStatus::Minimized || as == rhi::SwapchainStatus::Error) {
        gpu_.ring.end_frame(*f);
        gpu_.ring.wait_idle();
        sc_.recreate(win_.width(), win_.height());
        return as != rhi::SwapchainStatus::Error;
    }
    VkCommandBuffer cmd = f->cmd();
    if (bench_active()) bench_gpu_begin(*f, cmd);  // GPU timer scopes (the slot's last results, "frame" opens)
    const rhi::DeviceFns& fn = ctx_.vkd();
    const rhi::AcquireResult acq = gpu_.up.record_acquires(cmd);
    gpu_.renderer.set_time(static_cast<float>(now_s_));
    gview_.record_portraits(*f, cmd);  // planet portraits: before the main pass
    ui_.upload_pages(gpu_, gview_.portraits());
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
    const bool battle_view = (screen() == Screen::Battle || screen() == Screen::BattleLoad || (screen() == Screen::Menu && demo_session())) && bview_.active();
    const int world_view = galactic ? 1 : battle_view ? 2 : 0;
    if (world_view != world_view_) gpu_.renderer.reset_taa_history();
    if (world_view != 2) {  // #66 no fade outlives the battle view; a new battle's camera starts its own count
        frame_fade_.reset();
        fade_overview_seen_ = bview_.camera().overview_changes();
    }
    world_view_ = world_view;
    // the Anti-Aliasing list (t11; one mode since 2026-11-13) and the Upscaler / Upscaler Quality lists (2026-11-13)
    apply_aa_options(gview_.ropt, video_profile_.anti_alias, video_profile_.upscaler, video_profile_.upscale_quality);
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
    bview_.ropt.ambient_occlusion = adv_video_.ambient_occlusion;  // land battles only (render skips space / galactic)
    // The original's detail options on top of each view's own frame options (copies: the views keep theirs).
    render::RecordOptions gro = gview_.ropt, bro = bview_.ropt;
    gro.taa_provisional = bro.taa_provisional = bench_taa_provisional();  // BM2b: an uncounted frame leaves the TAA history
    if (detail_options_) {
        apply_detail_options(gro, adv_video_);
        apply_detail_options(bro, adv_video_);
        // t11: the settings with their own renderer entry points (texture mips, particle slots).
        gpu_.renderer.set_texture_reduction(texture_reduction(adv_video_.texture));
        gview_.set_particle_detail(particle_detail(adv_video_.particle));
        bview_.set_particle_detail(particle_detail(adv_video_.particle));
        // blob shadows follow the Shadow detail option: Off / Low / Medium / High = retail's ShadowDetail 0..3 (#1023).
        bview_.set_shadow_detail(shadow_level(adv_video_.shadow));
    }
    // [port: Gabriel] Render Scale (Advanced video): the share of the window's pixels the galactic / battle scene is drawn with.
    gro.render_scale = bro.render_scale = render_scale_value(adv_video_.render_scale);
    gro.gpu_timer = bro.gpu_timer = bench_gpu_timer();  // the renderer's scopes (null outside a benchmark)
    if (galactic) {
        ui::CameraParams cp = gview_.camera_params(w, h);
        bench_camera(cp, 1, w, h);  // a scenario's scripted camera
        const auto prep0 = Clock::now();
        // #727 0x2be640: the galactic pause, the mode's pause count (GalacticSim::paused: the battle banner, a story block)
        // or the port's session pause, which stops the ticks.
        gview_.set_paused((session_ && session_->pause_requested()) || (galaxy() && galaxy()->paused()));
        gview_.set_zoom_planet(zoom_planet_);  // #1245
        {  // #1027 the battle banner's planet runs the red colour cycle (0x3ca480 flag 1 while the banner is up)
            uint32_t bp = 0;
            if (const galactic::GalacticSim* g = galaxy(); g && choice_open_ && prompt_.planet != kInvalidPlanet &&
                                                         prompt_.planet < g->planets().size() &&
                                                         g->store().exists(g->planets()[prompt_.planet].object))
                bp = static_cast<uint32_t>(g->store().id(g->planets()[prompt_.planet].object));
            gview_.set_battle_planet(bp);
        }
        gview_.prepare(render_alpha(), now_s_, selected_planet_, &cp);
        ft_.prepare += static_cast<float>(ms_since(prep0));
        gview_.use_scene(gpu_);
        const auto wr0 = Clock::now();
        ok = gpu_.renderer.render(*f, cmd, pt, ui::to_view_matrices(cp, w, h), gview_.main, render::DrawMode::Lit, gro, &draw_stats_,
                                  nullptr, gview_.background);
        ft_.world_render += static_cast<float>(ms_since(wr0));
    } else if (battle_view) {
        // no selection circles while a linked battle's P11 input block holds (legacy docs/re/UI.md §1.3, flag 0x140a28c91).
        if (screen() == Screen::Battle && !cinematic_hides_hud() && !linked_ui_.input_blocked()) {
            // last HUD build's circles (one frame behind), then #731 the reinforcement-point region rings
            const std::vector<ui::SelectionBlob>& sel = ui_.tactical_hud.selection_blobs();
            if (region_blobs_.empty()) {
                bview_.set_selection_blobs(sel);
            } else {
                scene_selection_blobs_.assign(sel.begin(), sel.end());
                scene_selection_blobs_.insert(scene_selection_blobs_.end(), region_blobs_.begin(), region_blobs_.end());
                bview_.set_selection_blobs(scene_selection_blobs_);
            }
            bview_.set_heal_selection(synced_selection());                   // Force_Healing range blobs
        } else {
            bview_.set_selection_blobs({});  // load screen / attract demo: no selection
            bview_.set_heal_selection({});
        }
        // cu9g t03 bombing-run blob; the reinforcement drop preview takes the same slot (one pick at a time).
        bview_.set_bombing_blob(screen() != Screen::Battle ? std::nullopt
                                : targeting_.picks().strike() ? jam_blob(targeting_.strike_blob())
                                                  : reinforce_blob_);
        bview_.set_ability_rings(screen() == Screen::Battle ? ability_rings_ : std::vector<render::JamBlob>{});  // #1280
        const auto prep0 = Clock::now();
        bview_.set_pulse_time(now_s_);  // light effects run on wall time
        bview_.prepare(gpu_, render_alpha());
        ft_.prepare += static_cast<float>(ms_since(prep0));
        bview_.use_scene(gpu_);
        ui::CameraParams cp = bview_.camera_params(w, h);
        bro.tactical_overview = !bro.space && bview_.camera().overview_level() > 0;
        cinematic_camera(cp);  // the TSW firing shot + its shake replace the drawn view (the controller is untouched)
        bench_camera(cp, 2, w, h);  // a scenario's scripted camera replaces the drawn view in a benchmark run
        const float env_scale = detail_options_ ? environment_fade_scale(adv_video_.environment) : 1.0f;  // Environment detail [M]
        gpu_.renderer.set_object_fade(cp.fade_begin * env_scale, cp.fade_end * env_scale);
        for (int i = 0; i < 4; ++i) pt.clear[i] = bview_.clear_color(i);
        ok = gpu_.renderer.render(*f, cmd, pt, ui::to_view_matrices(cp, w, h), bview_.main, render::DrawMode::Lit, bro, &draw_stats_,
                                  nullptr, bview_.sky);
        // #66 FrameEffectAlpha over the world, before the HUD (0x25fb30 runs before the GUI draw 0x28c520).
        const uint32_t changes = bview_.camera().overview_changes();
        if (changes > fade_overview_seen_) frame_fade_.request();
        fade_overview_seen_ = changes;
        const render::FrameFade::Step fs = frame_fade_.frame();
        if (ok && (fs.alpha > 0.0f || fs.capture) &&
            !gpu_.renderer.apply_frame_fade(*f, cmd, slot.color.handle, slot.color.view, slot.color.vk_format(), {w, h},
                                            rhi::ImageState::TransferSrc, rhi::ImageState::TransferSrc, fs.alpha, fs.capture) &&
            fs.capture)
            frame_fade_.capture_failed();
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
        gf.advisor_page = advisor_loop_shown() ? static_cast<int32_t>(kAdvisorPage) : -1;  // FIXPASS_GALACTIC §4.2: Movie_galactic
        gf.advisor_alpha = advisor_movie_.alpha();
        gf.advisor_offset = advisor_offset();  // #725
        gf.advisor_color = hud_consts_.cb_movie_color;  // #734 CB_Movie_Color
        gf.build_buttons = hud_consts_.strategic_build_buttons;  // #698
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
    } else if (screen() == Screen::Battle && battle_view && !cinematic_hides_hud()) {  // no HUD during the cinematic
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
        if (ui_.tactical_shells_ok) {
            drawer = &ui_.tactical_drawer;
            shells = &ui_.tactical_shells;
            layout = &ui_.tactical_hud.layout();
        }
    }
    // ui2 t06 (legacy docs/re/STORY_PRESENTATION_REWARDS.md 5.6): SHOW_COMMAND_BAR 0 hides the command bar and the HUD built on it (a hide
    // counter: nested hides need matching shows); the story overlay, dialogs and cursor stay.
    if (story_present_.command_bar_hidden() && (galactic || (screen() == Screen::Battle && battle_view))) {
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
        if (audio_opts_.subtitles && ui_.fonts)
            if (const std::string_view id = full_movie_.caption(); !id.empty())
                if (const std::u16string* t = ui_.text.find(id))
                    ui::add_movie_caption(dialogs, 1, *ui_.fonts, *canvas, ui::gui_unescape(ui::utf16_to_utf32(*t)),
                                          ui::movie_caption_style(data_.db.constants()));
        draw_text_crawl(dialogs, *canvas);  // Movies.xml Text_Crawl_Name
    }
    // Panels (hero roster, black market, sabotage, corruption, hack) on top of the HUD list; their shells draw at the
    // HUD's ShellModels step.
    std::vector<ui::HudDrawList> panel_lists;
    const bool battle_hud = screen() == Screen::Battle && battle_view && !cinematic_hides_hud();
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
    std::string backdrop;
    if (battle_view && screen() == Screen::Menu) {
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
    if (fade_state_ != 0) {  // first main-menu open: black over the menu until the demo ticked 4 frames, then a 2 s fade
        const sim::TacticalBattle* fb = demo_session() ? session_->battle() : nullptr;
        if (!demo_session()) {
            fade_state_ = 0;
        } else if (fade_state_ == 1 && fb && fb->frame() >= 4) {
            fade_state_ = 2;
            fade_t0_ = now_s_;
        }
        const double alpha = fade_state_ == 1 ? 1.0 : 1.0 - (now_s_ - fade_t0_) / 2.0;
        if (fade_state_ == 2 && alpha <= 0.0) fade_state_ = 0;
        if (fade_state_ != 0) {
            ui::HudQuad q;
            q.min = canvas->pixel_to_canvas(0.0f, static_cast<float>(h));
            q.max = canvas->pixel_to_canvas(static_cast<float>(w), 0.0f);
            q.color = {0, 0, 0, static_cast<uint8_t>(std::clamp(alpha, 0.0, 1.0) * 255.0 + 0.5)};
            dialogs.add(ui::kHudLayers - 1, ui::HudList::Alpha, q);
        }
    }
    // Playtest QA D1: the end-of-battle hold ends in a fade to black over its last 2 s [port]
    if (const sim::TacticalBattle* hb = battle(); hb && hb->end_hold_active()) {
        const float fade = 1.0f - std::min(static_cast<float>(hb->end_hold_frames_left()) / 60.0f, 1.0f);
        ui::HudQuad q;
        q.min = canvas->pixel_to_canvas(0.0f, static_cast<float>(h));
        q.max = canvas->pixel_to_canvas(static_cast<float>(w), 0.0f);
        q.color = {0, 0, 0, static_cast<uint8_t>(fade * 255.0f + 0.5f)};
        dialogs.add(ui::kHudLayers - 1, ui::HudList::Alpha, q);
    }
    info_.build_overlay(dialogs);  // data-chart lines over IDC_DATA_CHART_IMAGE
    if (credits_.active() && !credits_.build(dialogs, *ui_.fonts, *canvas, now_s_, &hud_images_)) end_credits();  // ended
    if (rename_.active()) rename_.build(dialogs, *ui_.fonts, *canvas, now_s_);  // [port] fleet / ship rename prompt
    if (overlay_.shown()) {  // the frame-time overlay, top layer of the dialogs list (under the cursor)
        overlay_.read_ticks();
        overlay_.build(dialogs, *canvas, *ui_.fonts);
    }
    ui::HudDrawList cursor_list;
    if (!bench_active()) update_cursor(cursor_list);  // BM2a: no cursor
    if (drawer) drawer->make_resident(gpu_.renderer);
    if (panel_shells_ok_) panel_drawer_.make_resident(gpu_.renderer);
    // Radar event models (tactical HUD only): uploaded the first time a ping names them, drawn at the Models2 step.
    std::span<const ui::HudModelDraw> radar_models;
    if (ui_.radar_models_ok && battle_hud && !galactic) {
        radar_models = ui_.tactical_hud.radar_models();
        std::string merr;
        if (!radar_models.empty() && !ui_.radar_drawer.prepare(gpu_.renderer, radar_models, &merr))
            std::fprintf(stderr, "radar event models: %s\n", merr.c_str());
        ui_.radar_drawer.make_resident(gpu_.renderer);
    }
    ui::HudTarget ht;
    ht.color = slot.color.handle;
    ht.color_view = slot.color.view;
    ht.depth = slot.depth.handle;
    ht.depth_view = slot.depth.view;
    ht.extent = {w, h};
    ht.before = ht.after = rhi::ImageState::TransferSrc;
    render::DrawStats shell_stats{};
    const auto hr0 = Clock::now();
    ok = gpu_.hud.record(
             *f, cmd, ht, *canvas, hud_list, ui_.fonts.get(),
             [&](VkCommandBuffer c, const ui::HudFrameStep& step) {
                 if (step.kind == ui::HudStepKind::Models2 && !radar_models.empty()) {
                     render::DrawStats s3;
                     ui_.radar_drawer.draw(gpu_.renderer, *f, c, *canvas, radar_models, &s3);
                     shell_stats.pending_pipeline += s3.pending_pipeline;
                 }
                 if (step.kind == ui::HudStepKind::ShellModels && drawer && shells && layout) {
                     render::DrawStats s1;
                     drawer->draw(gpu_.renderer, *f, c, *canvas, *shells, *layout, step.first, &s1);
                     shell_stats.pending_pipeline += s1.pending_pipeline;
                 }
                 if (step.kind == ui::HudStepKind::ShellModels && panel_shells_ok_ && !panel_lists.empty()) {
                     for (ui::HudPanel* p : panels())
                         if (p->open()) {
                             render::DrawStats s2;
                             panel_drawer_.draw(gpu_.renderer, *f, c, p->canvas(), panel_shells_, p->layout(), step.first, &s2);
                         }
                 }
             },
             nullptr, &dialogs, cursor_ok_ && !bench_active() ? &cursor_list : nullptr) &&
         ok;
    ft_.hud_record += static_cast<float>(ms_since(hr0));
    draw_stats_.pending_pipeline += shell_stats.pending_pipeline;
    // Options > Video > Gamma over the finished frame (world + HUD), 50 = identity (t11).
    if (detail_options_ && ok) {
        const float gamma = gamma_value(video_profile_.gamma);
        (void)gpu_.renderer.apply_gamma(*f, cmd, slot.color.handle, slot.color.view, slot.color.vk_format(), {w, h},
                                        rhi::ImageState::TransferSrc, rhi::ImageState::TransferSrc, gamma);  // a failure logs; the frame goes out ungammed
    }
    // Present: blit the frame into the swapchain image; optional readback for a PNG.
    const VkImage sw = sc_.image(image);
    rhi::cmd_barrier(fn, cmd, rhi::transition(sw, rhi::ImageState::Undefined, rhi::ImageState::TransferDst));
    const VkExtent2D sx = sc_.extent();
    VkImageBlit2 region{};
    region.sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2;
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.srcOffsets[1] = {static_cast<int32_t>(w), static_cast<int32_t>(h), 1};
    // The whole swapchain: a 4:3 frame (Widescreen off, game_view_rect) is stretched sideways as retail does.
    region.dstOffsets[1] = {static_cast<int32_t>(sx.width), static_cast<int32_t>(sx.height), 1};
    VkBlitImageInfo2 bi{};
    bi.sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2;
    bi.srcImage = slot.color.handle;
    bi.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    bi.dstImage = sw;
    bi.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    bi.regionCount = 1;
    bi.pRegions = &region;
    bi.filter = VK_FILTER_LINEAR;
    fn.vkCmdBlitImage2(cmd, &bi);
    rhi::cmd_barrier(fn, cmd, rhi::transition(sw, rhi::ImageState::TransferDst, rhi::ImageState::Present));
    const bool readback = !ctl_.shot_path.empty();
    if (readback) {
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {w, h, 1};
        fn.vkCmdCopyImageToBuffer(cmd, slot.color.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, targets_.readback.handle, 1, &copy);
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
    if (bench_active()) bench_gpu_end(cmd);  // "frame" closes (world, HUD, gamma, present blit, readback)
    rhi::FrameSubmit fs;
    fs.waits = {waits, nw};
    fs.signals = {&signal, 1};
    if (!gpu_.ring.end_frame(*f, fs)) return false;
    bench_.drawn = true;
    const auto wait1 = Clock::now();
    const rhi::SwapchainStatus ps = sc_.present(image);
    ft_.wait += static_cast<float>(ms_since(wait1));
    if (ps == rhi::SwapchainStatus::OutOfDate || ps == rhi::SwapchainStatus::Suboptimal || as == rhi::SwapchainStatus::Suboptimal) {
        gpu_.ring.wait_idle();
        sc_.recreate(win_.width(), win_.height());
    } else if (ps == rhi::SwapchainStatus::Error) {
        return false;
    }
    if (readback) {
        const auto wait2 = Clock::now();
        gpu_.ring.wait_idle();
        ft_.wait += static_cast<float>(ms_since(wait2));
        gpu_.alloc.invalidate(targets_.readback.alloc);
        const auto* px = static_cast<const uint8_t*>(targets_.readback.mapped());
        std::vector<uint8_t> rgba(px, px + static_cast<size_t>(w) * h * 4);
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
        const bool wrote = render::write_png_rgba(ctl_.shot_path, w, h, rgba);
        std::printf("%s %s (%s: %u draws, %u instances)\n", wrote ? "wrote" : "FAILED", ctl_.shot_path.c_str(), screen_name(screen()), draw_stats_.draws,
                    draw_stats_.instances);
        if (!wrote) ctl_.smoke_ok = false;
        ctl_.shot_path.clear();
        ctl_.shot_done = true;
    }
    return ok;
}

// ------------------------------------------------------------------------------------------------ frame
void App::frame() {
    {  // the previous frame's phase times, closed at this frame's start (frame cap and window pump included)
        const Clock::time_point start = Clock::now();
        if (frame_t0_ != Clock::time_point{}) {
            ft_.frame = static_cast<float>(std::chrono::duration<double, std::milli>(start - frame_t0_).count());
            overlay_.add_frame(ft_);
            if (bench_active()) bench_sample(ft_);  // BM2a: the frame just closed, when it was a measured one
        }
        ft_ = {};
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
        gpu_.ring.wait_idle();
        sc_.recreate(win_.width(), win_.height());
        rebuild_targets();
    }
    // 1. Input (script frames replace the window in smoke runs).
    ui::InputFrame raw;
    if (!script_.empty()) {
        raw = idle_frame();
        if (script_step_ < script_.size()) {
            if (ctl_.hold_release) ctl_.hold_sim = ctl_.hold_release = false;
            ScriptStep& s = script_[script_step_];
            // Story dialogs fire whenever the plots say so: outside the story steps the script closes one after 30 frames.
            if (ui_.gui.find(ui::dlg::kStory) && s.name.find("story") == std::string::npos) {
                if (++story_dialog_frames_ > 30) {
                    ui_.gui.close(ui::dlg::kStory);
                    std::printf("script: story dialog closed\n");
                }
            } else {
                story_dialog_frames_ = 0;
            }
            if (s.run(*this, raw)) {
                std::printf("script: %s done (frame %" PRIu64 ", %s, tick %" PRIu64 ")\n", s.name.c_str(), frames_, screen_name(screen()),
                            session_ ? session_->host().frame() : 0);
                std::fflush(stdout);  // a killed or stuck run still shows how far it came
                ++script_step_;
                step_frames_ = 0;
            } else if (++step_frames_ % 1800 == 0) {
                std::printf("script: still on '%s' (frame %" PRIu64 ", %u frames in)\n", s.name.c_str(), frames_, step_frames_);
                std::fflush(stdout);
            }
            if (script_step_ < script_.size() && step_frames_ > s.timeout_frames) {
                std::fprintf(stderr, "script: step '%s' timed out (%s); dialogs:", s.name.c_str(), screen_name(screen()));
                for (const std::string& n : ui_.gui.open_names()) std::fprintf(stderr, " %s", n.c_str());
                std::fprintf(stderr, "\n");
                ctl_.failed = true;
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
    if (raw.keys_pressed.test(kVkF11)) {  // the frame-time overlay; the key is not passed on
        overlay_.set_shown(!overlay_.shown(), opt_.profile);
        raw.keys_pressed.set(kVkF11, false);
        raw.keys_down.set(kVkF11, false);
    }
    cinematic_input(raw);  // the cinematic controller takes the mouse first (legacy docs/re/TSW_PLANET_DESTROY.md §11.2)
    std::u32string typed = printable(win_.take_text());
    if (bench_active()) typed.clear();
    // [port: Gabriel] The fleet / ship rename prompt takes the keyboard while open (typed text, Backspace, Enter, Esc): no
    // key reaches the camera, the hotkeys, the dialogs or the pause menu. It closes when its screen does (galactic for
    // fleets and ships, the battle for a fleet group, #176).
    if (rename_.active()) {
        if (screen() != (rename_.fleet_group() ? Screen::Battle : Screen::Galactic) || !session_ || ui_.gui.has_focus()) {
            rename_.close();
        } else {
            const ui::RenamePrompt::Result r =
                rename_.update(typed, raw.keys_pressed.test(ui::vk::kBack), raw.keys_pressed.test(ui::vk::kReturn),
                               raw.keys_pressed.test(ui::vk::kEscape));
            if (r == ui::RenamePrompt::Result::Submit && rename_.fleet_group()) {
                submit(commands::fleet_order::rename(static_cast<uint16_t>(rename_.object()), rename_.utf8()), false);
            } else if (r == ui::RenamePrompt::Result::Submit) {
                const std::string raw_name = rename_.utf8();
                const uint32_t object = rename_.object();
                const commands::SubmitResult queued = submit(commands::rename_object_event(object, raw_name), false);
                std::string name;
                if (queued.ok() && commands::normalize_object_name(raw_name, name))
                    pending_renames_[object] = {queued.scheduled_tick, std::move(name)};
            }
            typed.clear();
            raw.keys_pressed = {};
            raw.keys_down = {};
        }
    }
    // OI host: attract demo (idle clock, idle pause, map cycle); input reaches the menus as usual.
    attract_step(raw);
    // 2. Routing: overlay -> dialogs -> HUD -> world.
    ui::RouteHooks hooks;
    hooks.dialog_hit = [this](int32_t x, int32_t y) { return ui_.gui.hit(x, y); };
    hooks.dialog_focus = [this] { return ui_.gui.has_focus(); };
    // A running targeted-ability pick (not under a dialog or the pause menu) takes the presses before dialogs and the HUD.
    hooks.targeting_active = [this] { return screen() == Screen::Battle && targeting_.picks().is(game::WorldPick::Ability) && !paused_ && !ui_.gui.has_focus(); };
    // HUD hit test: open panels first, then the galactic / tactical HUD (hud_panels.hpp host wiring).
    auto panel_hit = [this](int32_t x, int32_t y) {
        for (ui::HudPanel* p : panels())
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
            if (panel_hit(input_.mouse_x(), input_.mouse_y()) >= 0) return true;  // an open panel's component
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
                                    !paused_ && !ui_.gui.has_focus() && !cinematic_hides_hud() && !linked_ui_.input_blocked() &&
                                    !story_present_.controls_locked();
        hooks.chord_first_eligible = [this](ui::Button b) { return !input_.button(b).in_double_press; };
    }
    router_.route(raw, hooks, routed_);
    target_input_.update(raw);
    gui_events_.clear();
    // #426 (docs/re/CREDITS_ROLL.md, key handler 0x61fe0 [H]): Esc or Space skips the roll, and other keys do nothing.
    // [port] a click skips it too; retail's mouse path was not traced.
    if (credits_.active() && (input_.button(ui::Button::Left).click || input_.button(ui::Button::Right).click ||
                              input_.key_pressed(ui::vk::kEscape) || input_.key_pressed(ui::vk::kSpace)))
        end_credits();
    ui_.gui.update(raw, routed_, now_s_, gui_events_, typed);
    std::vector<ui::MenuAction> acts;
    ui_.front.update(gui_events_, raw, acts);
    handle_menu_actions(acts);
    poll_mod_check();  // a finished mod load report goes to the picker
    {  // in-game screens: battle end, retreat, planet info, buy units, story, holocron (P4)
        std::vector<ui::ScreenAction> sacts;
        std::vector<commands::EventData> scmds;
        screens_.update(gui_events_, sacts, scmds);
        info_.update(gui_events_, sacts);
        handle_screen_actions(sacts);
        for (commands::EventData& e : scmds) submit(std::move(e));  // e.g. the confirmed Retreat
    }
    if (ui_.load.is_open()) {
        std::vector<ui::LoadScreenEvent> lev;
        ui_.load.update(gui_events_, lev);
        for (const ui::LoadScreenEvent& e : lev)
            if (e.kind == ui::LoadScreenEvent::Kind::Begin && flow_.on(ScreenEvent::LoadScreenDone)) {
                audio_.music(MusicScene::Battle, local_faction(), bview_.space(), battle_terrain());
                // #1490: play the letterboxed space battle entry fly-in before revealing the tactical HUD
                // (when In_Game_Cinematics is on and not suppressed by a linked story battle).
                const sim::TacticalBattle* b = battle();
                const bool linked_battle = b && b->request().linked;
                if (cine_.enabled && bview_.space() && !linked_battle && !story_hides_hud()) {
                    cine_.entry_left = 5.5;
                    cine_.letterbox.slide_in();
                }
            }
    }
    // ui2 t09 (REWARDS 5.1): the LOCK_CONTROLS reward swallows all HUD and world input (buttons, wheel, keys, hover) while the
    // galactic map or a battle is up. Dialogs keep working, and Esc stays so the player is never shut out of the pause menu [port].
    if (story_present_.controls_locked() && (screen() == Screen::Galactic || screen() == Screen::Battle) && !ui_.gui.has_focus()) {
        const bool esc_pressed = routed_.world.keys_pressed.test(ui::vk::kEscape), esc_down = routed_.world.keys_down.test(ui::vk::kEscape);
        routed_.hud.clear();
        routed_.hover_component = -1;
        routed_.world.buttons_down = routed_.world.buttons_pressed = routed_.world.buttons_released = 0;
        routed_.world.chord_orbit_active = false;
        routed_.world.chord_dx = routed_.world.chord_dy = 0;
        routed_.world.wheel = 0.0f;
        routed_.world.keys_down = {};
        routed_.world.keys_pressed = {};
        routed_.world.keys_down.set(ui::vk::kEscape, esc_down);
        routed_.world.keys_pressed.set(ui::vk::kEscape, esc_pressed);
    }
    input_.update(routed_.world);
    if (screen() == Screen::Movie) movie_step();
    // bkc1 t01 (BKC1_RE_ANSWERS Q1 step 2): an in-game full-screen Bink takes the key first: Esc or Space stops it
    // unless the movie is Cannot_Skip, and neither the pause menu nor Story_Handle_Esc sees that Esc.
    const bool movie_key = session_ && !paused_ && screen() != Screen::Movie && full_movie_.playing() &&
                           (input_.key_pressed(ui::vk::kEscape) || input_.key_pressed(ui::vk::kSpace));
    if (movie_key && !full_movie_.cannot_skip()) {
        story_ui_.movie_done(full_movie_.name());  // as a movie that ends by itself (STORY_MOVIE_DONE)
        full_movie_.stop(audio_);
        next_end_movie();  // #725 the campaign-end chain goes on
    }
    if (!movie_key && session_ && !paused_ && (screen() == Screen::Galactic || screen() == Screen::Battle) && routed_.keys_to_world &&
        input_.key_pressed(ui::vk::kEscape) && script_.empty() &&
        !(screen() == Screen::Battle && targeting_.picks().escape_goes_to_pick())) {
        // bkc1 t01 (BKC1_RE_ANSWERS Q1): with the story's cinematic camera on, Esc goes to the plots' Story_Handle_Esc
        // and consumes the key (no pause menu); otherwise it opens the pause menu.
        if (!session_->story_esc()) {
            paused_ = true;  // (Esc during a targeted-ability / reinforcement / bombing-run / beacon pick only cancels the pick: battle_input)
            ui_.front.show_pause_menu();
        }
    }
    // legacy docs/re/MAIN_LOOP.md §1.5: the pause menu and the full-screen dialogs it opens (options and their pages, save / load, quit
    // confirm) set the tactical pause in single player - no ticks while any of them is open, whatever opened it.
    if (session_ && !demo_session() && (screen() == Screen::Galactic || screen() == Screen::Battle) && menu_dialog_open()) paused_ = true;
    if (paused_ && !menu_dialog_open()) paused_ = false;
    if (paused_ || ui_.gui.has_focus()) {
        targeting_.picks().pause();  // an ability pick does not outlive the pause menu / a dialog
        if (bview_.active()) bview_.camera().cancel_drag();  // release orbit/roll drag & cursor lock immediately
    }
    if (session_ && !paused_) {
        if (screen() == Screen::Galactic) galactic_input();
        else if (screen() == Screen::Battle) battle_input();
    }
    // Sync Win32 cursor lock for Tactical 360 orbit / roll dragging; always release on pause, dialogs, focus loss, or screen change.
    const bool want_cursor_lock = live_input() && win_.app_active() && screen() == Screen::Battle && session_ && !paused_ &&
                                  !ui_.gui.has_focus() && !cinematic_hides_cursor() && bview_.active() &&
                                  bview_.camera().wants_cursor_lock();
    win_.set_cursor_locked(want_cursor_lock);
    // #727 the space reinforcement grid (ui::space_reinforce_overlay_shown: FoC while the reinforcement list is open; with
    // SpaceReinforceFeedbackOnlyWhileDragging while a drop point is being picked). battle_input does not run while paused
    // or outside the battle screen, so the flag is kept here too.
    if (bview_.active())
        bview_.set_space_reinforcement_overlay(screen() == Screen::Battle && bview_.space() && space_reinforce_overlay_now());
    // 3. Sim, then the story's presentation ops (movies, audio) of the ticks just run; Lua movies advance.
    if (battle_view_pending_ && load_intro_frames_ == 0) start_battle_view();  // the load screen is already up
    story_script_mode_check();  // before the sim and the Lua ops of this frame (a new mode's first calls must survive)
    {
        const auto sim0 = Clock::now();
        step_sim();
        ft_.sim = static_cast<float>(ms_since(sim0));
    }
    cinematic_step();  // shot clock from the tactical frame, timer end, letterbox slide
    if (screen() == Screen::Menu && demo_session()) {  // OI host: the attract demo's camera; a finished demo battle restarts
        if (session_->skirmish_over() && !start_attract_map()) stop_attract();
        else demo_camera();
    }
    lua_presentation();
    linked_ui_step();  // after this frame's Lua ops
    hologram_step();  // #331 the corruption talking head (External Hologram), every galactic frame, story or not
    story_reward_step();  // L1/S4 wave 1: START_MOVIE / MULTIMEDIA reward media
    story_script_frame();  // the script's bars / camera moves / camera rewards, mode-change reset
    if (screen() == Screen::Galactic && session_) galactic_screens();
    if (bench_active()) bench_autopilot();  // BM2a: battle prompts, load screens, battle-end and story dialogs, movies
    if (screen() != Screen::Movie) {
        if (full_movie_.playing() && !full_movie_.update(dt_, gpu_.hud, kMoviePage)) {
            if (credits_movie_ && full_movie_.name() == "Credits") {  // #426: the looped Credits movie failed mid-roll
                credits_movie_ = false;
                credits_.set_black_backdrop(true);
            } else {
                story_ui_.movie_done(full_movie_.name());  // L1/S4 wave 1: STORY_MOVIE_DONE (an in-game full-screen movie ended)
            }
            full_movie_.stop(audio_);
            next_end_movie();  // #725 the campaign-end chain goes on
        }
        if (advisor_movie_.playing()) {
            const uint16_t page = story_movie_ && story_page_ >= 0 ? static_cast<uint16_t>(story_page_) : kAdvisorPage;
            advisor_movie_.update(dt_, gpu_.hud, page);
            if (page != kAdvisorPage && advisor_movie_.has_frame()) ui_.pages.set_loaded(page, advisor_movie_.width(), advisor_movie_.height());
        }
    }
    story_ui_step();  // L1/S4 wave 1: this frame's UI notifications for the story
    // 4. Render, 5. audio (listener from the camera).
    if (screen() == Screen::Quit) return;
    // BM2a: a PNG of every Nth counted frame (named by its index; an unsettled frame is drawn again under the same name).
    if (bench_measuring() && opt_.bench.png_every && ctl_.shot_path.empty()) {
        const uint64_t idx = bench_fixed() ? bench_.clock.frames() : static_cast<uint64_t>(bench_.frame_ms.size());
        if (idx % opt_.bench.png_every == 0) {
            char name[64];
            std::snprintf(name, sizeof name, "/bench_%06" PRIu64 ".png", idx);
            ctl_.shot_path = opt_.bench.png_dir + name;
        }
    }
    const auto render0 = Clock::now();
    if (session_ && !pending_renames_.empty()) {
        const uint64_t frame = session_->host().frame();
        std::erase_if(pending_renames_, [frame](const auto& rename) { return rename.second.tick <= frame; });
    }
    const bool rendered = render_frame();
    ft_.render = static_cast<float>(ms_since(render0));
    if (!rendered) {
        std::fprintf(stderr, "render failed\n");
        ctl_.smoke_ok = false;
        flow_.on(ScreenEvent::Quit);
        return;
    }
    end_load_intro_frame();
    if (bench_active()) bench_frame_end();
    const bool cinematic = presentation_cinematic() || cine_.shot.active();  // OI host: Lua / TSW cinematic camera -> listener rules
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
    story_lua_log();
    // aud2 t04 (legacy docs/re/AUDIO.md §6.1 / §2.3): audio updates and music only while this application is active. Smoke, hidden and
    // benchmark runs (no live input) never pause: their audio clock must not depend on window focus.
    audio_.set_app_active(win_.app_active() || !live_input());
    // BM2a: in a benchmark the audio clock runs on the sim (1/30 s per tick that ran this frame) and a speech's end is
    // taken now, before any later tick, so its STORY_SPEECH_DONE goes in before the next tick in every run.
    audio_.update(bench_active() ? (bench_.ticked ? 1.0f / 30.0f : 0.0f) : dt_);
    if (bench_active() && session_ && !demo_session()) {
        for (const std::string& e : audio_.take_speech_done()) {
            story_ui_.speech_done(e);
            intro_movie_speech_done(e);
        }
        for (const sim::StoryUiNotification& n : story_ui_.take()) bench_.story_pending.push_back(n);
    }
    ++frames_;
    if (frames_ % 60 == 0 && !opt_.hidden) {
        char title[256];
        std::snprintf(title, sizeof title, "Alamo - %s - tick %" PRIu64 ", %u draws", screen_name(screen()), session_ ? session_->host().frame() : 0,
                      draw_stats_.draws);
        win_.set_title(title);
    }
}

// ------------------------------------------------------------------------------------------------ presentation on/off check
bool App::crc_check() {
    if (!session_) {
        std::fprintf(stderr, "crc check: no session\n");
        return false;
    }
    session_->host().capture_crc_now();  // both logs end with the current tick (checkpoint cadence)
    const CrcLog& on = session_->host().crc_log();
    const uint64_t ticks = session_->ticks();
    CrcLog off;
    if (session_->loaded()) {  // N1 / t09: the same save loaded again, then the stream recorded after the load
        jobs::JobSystem js(jobs::JobSystemConfig{opt_.workers});
        std::string err;
        std::unique_ptr<GameSession> replay = load_game(data_, js, loaded_save_, &err, &recording_);
        if (!replay) {
            std::fprintf(stderr, "replay: %s\n", err.c_str());
            return false;
        }
        for (uint64_t i = 0; i < ticks; ++i) replay->tick();
        replay->host().capture_crc_now();
        off = replay->host().crc_log();
    } else {
        jobs::JobSystem js(jobs::JobSystemConfig{opt_.workers});
        GameSession replay(data_, js, session_->spec());
        std::vector<std::string> diag;
        if (!replay.start(&diag, &recording_, nullptr)) {
            for (const std::string& d : diag) std::fprintf(stderr, "replay: %s\n", d.c_str());
            return false;
        }
        for (uint64_t i = 0; i < ticks; ++i) replay.tick();
        replay.host().capture_crc_now();
        off = replay.host().crc_log();
    }
    if (!opt_.png_dir.empty() && !opt_.smoke.empty()) {  // the run's CRC log and command stream, for cross-build comparisons
        std::string e;
        const std::string base = opt_.png_dir + "/game_smoke_" + opt_.smoke;
        if (!on.save(base + ".crc", &e) || !recording_.save(base + ".rec", &e)) std::fprintf(stderr, "crc / recording save: %s\n", e.c_str());
    }
    const CrcDivergence d = first_divergence(on, off);
    std::printf("presentation on vs off (replay of %zu recorded batches): %zu vs %zu records, final %016" PRIx64 " vs %016" PRIx64 ": %s\n",
                recording_.batches.size(), on.records.size(), off.records.size(), final_crc(on), final_crc(off), d.message.c_str());
    return !d.diverged && on.records.size() == off.records.size() && !on.records.empty();
}

}  // namespace alamo_game_app
