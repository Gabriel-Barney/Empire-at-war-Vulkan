#include "game_render.hpp"
#include "battle_overlays.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "alamo/core/ascii.hpp"
#include "alamo/galactic/economy.hpp"  // #314 kFramesPerSecond
#include "alamo/core/host_fs.hpp"
#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/game/mod_check.hpp"  // prebuild_mod_effects
#include "alamo/game/hud_feeds.hpp"
#include "alamo/render/galactic/galactic_view_options.hpp"
#include "alamo/render/pipelines.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/ui/render_bridge.hpp"

namespace alamo::game {

namespace {

data::XmlDocument read_xml(const FileProvider& files, const char* path) {
    std::vector<uint8_t> bytes;
    if (!files.read(path, bytes)) return data::XmlDocument::parse(std::string_view(), path);
    return data::XmlDocument::parse(bytes, path);
}

// every GameConstants reader of alamo_game takes the <GameConstants> root GameData already parsed
// (GameDatabase::constants().element, null when the file is missing or has no root): GameConstants.xml is read once.
const data::XmlNode& game_constants(const GameData& gd) { return gd.db.constants().element; }

ui::UiConstants ui_constants(const GameData& gd) {
    const data::XmlNode& root = game_constants(gd);
    return root ? ui::parse_ui_constants(root) : ui::UiConstants{};
}

// --- OI render: R2 galactic light record (STRATEGIC_GAPS §6.1: GameConstants Galactic_Zoom_*_Light_*), read once per
// game data (frame thread only) ---
const render::GalacticLightSettings& galactic_light_settings(const GameData* gd) {
    static const GameData* loaded_for = nullptr;
    static render::GalacticLightSettings settings;
    if (gd && gd != loaded_for) {
        settings = render::load_galactic_light_settings(game_constants(*gd));
        loaded_for = gd;
    }
    return settings;
}
// --- end OI render ---

}  // namespace

// ------------------------------------------------------------------------------------------------ targets
bool FrameTargets::create(rhi::Allocator& a, uint32_t n, uint32_t w, uint32_t h) {
    width = w;
    height = h;
    slots.resize(n);
    for (Slot& s : slots) {
        rhi::ImageDesc cd;
        cd.format = rhi::Format::RGBA8;
        cd.width = w;
        cd.height = h;
        cd.mips = 1;
        cd.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |  // sampled by Renderer::draw_gamma
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        cd.name = "game.color";
        rhi::ImageDesc dd = cd;
        dd.format = rhi::Format::D32F;
        dd.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        dd.name = "game.hud_depth";
        if (!a.create_image(cd, s.color) || !a.create_image(dd, s.depth)) return false;
    }
    return a.create_buffer(static_cast<VkDeviceSize>(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, rhi::MemoryUsage::Readback, readback);
}

void FrameTargets::destroy(rhi::Allocator& a) {
    for (Slot& s : slots) {
        if (s.color) a.destroy(s.color);
        if (s.depth) a.destroy(s.depth);
    }
    slots.clear();
    if (readback) a.destroy(readback);
}

// ------------------------------------------------------------------------------------------------ GPU core
bool GpuCore::init(rhi::Context& c, const GameData& d, jobs::JobSystem& j, const std::string& cache_dir, std::string* err) {
    ctx = &c;
    data = &d;
    simulation = &j;
    js = render_pool ? render_pool.get() : &j;
    rhi::FrameRingDesc fd;
    fd.frames_in_flight = 2;
    fd.uniform_bytes = 128ull << 20;
    fd.recording_threads = render::ring_recording_threads(1, js->slot_count());
    if (!alloc.init(c) || !up.init(c, alloc) || !ring.init(c, alloc, fd)) {
        if (err) *err = "rhi init failed";
        return false;
    }
    (void)crumbs.init(c, alloc, fd.frames_in_flight);  // without them the report says so
    // with a mod mounted, its .fx sources are compiled into the FxCache before the first effect loads, so the
    // loader takes them in place of the .fxo as the original does (docs/MODS.md "Effects and shaders in mods"); without fxc the t11 fallback stays.
    const FxPrebuild fx = prebuild_mod_effects(d);
    if (fx.ran && !fx.sources.empty()) {
        size_t ok = 0;
        for (const FxPrebuildSource& f : fx.sources) {
            if (f.ok) ++ok;
            else std::fprintf(stderr, "fx prebuild: %s not compiled: %s\n", f.path.c_str(), f.error.c_str());
        }
        std::fprintf(stderr, "fx prebuild: %zu of %zu .fx sources compiled (fxc %s, %.0f ms)\n", ok, fx.sources.size(),
                     fx.fxc.empty() ? "not found" : fx.fxc.c_str(), fx.ms);
    }
    effects = std::make_unique<render::EffectCache>(d.files.get());
    render::RendererDesc rd;
    rd.color_format = kColorFormat;
    rd.depth_format = kDepthFormat;
    rd.js = js;
    rd.effects = effects.get();
    rd.pipeline_cache_dir = cache_dir.empty() ? render::default_pipeline_cache_dir() : path_from_utf8(cache_dir);
    if (!cache_dir.empty()) rd.shader_cache_dir = path_from_utf8(cache_dir) / "shaders";
    // #733 the occlusion silhouettes (0x140b169e0, read by 0x3a9630 / 0x3be4b0 [H]); FoC sets it true.
    // ledger: consumes GameConstants.Occlusion_Silhouettes_Enabled
    rd.occlusion_silhouettes = d.db.constants().get_bool("Occlusion_Silhouettes_Enabled", false);
    if (!renderer.init(c, alloc, up, rd)) {
        if (err) *err = "renderer init failed";
        return false;
    }
    renderer.set_frame_ring(&ring);
    renderer.set_breadcrumbs(&crumbs);
    ui::HudRendererDesc hd;
    hd.color_format = kColorFormat;
    hd.depth_format = kDepthFormat;
    if (!hud.init(c, alloc, up, hd)) {
        if (err) *err = "HUD renderer init failed";
        return false;
    }
    cache = std::make_unique<assets::AssetCache>(*d.files, effects->model_load_options());
    streamer = std::make_unique<render::ModelStreamer>(renderer, *cache, *js);
    resolver = std::make_unique<render::GameTypeResolver>(d.db);
    if (!resolver->load_render_xml(*d.files)) std::fprintf(stderr, "hardpoint XML not found: damage decals use the name rule\n");
    return true;
}

void GpuCore::shutdown() {
    if (!ctx) return;
    ring.wait_idle();
    ctx->wait_idle();
    renderer.set_scene_hook(nullptr);
    if (streamer) streamer->destroy_all();
    streamer.reset();
    hud.shutdown();
    renderer.collect_released();
    renderer.shutdown();
    cache.reset();
    effects.reset();
    crumbs.shutdown();
    ring.shutdown();
    up.shutdown();
    alloc.shutdown();
    ctx = nullptr;
}

// ------------------------------------------------------------------------------------------------ galactic
void GalacticView::init(GpuCore& gpu, const GameData& data, std::vector<render::FactionColor> colors, render::RouteLineStyle style) {
    gpu_ = &gpu;
    colors_ = std::move(colors);
    style_ = style;
    // FIXPASS_GALACTIC §3: the corruption path settings (GameConstants; the evil side name is in the galactic rules).
    corruption_path_ = render::load_corruption_path_settings(game_constants(data));
    cycle_speed_ = data.db.constants().get_float("GUI_Cycle_Speed", cycle_speed_);     // ledger: consumes GameConstants.GUI_Cycle_Speed
    cycle_darken_ = data.db.constants().get_float("GUI_Darken_Level", cycle_darken_);  // ledger: consumes GameConstants.GUI_Darken_Level
    // #734 GUI_Cycle_Color: retail's planet pulses (0x3ca480 / 0x3ea1b0) overwrite it with (6, 0, 0), which
    // cycle_light_scale uses; its one live reader is the Find_Weakness mark (BattleView::start, #1343).
    // #1244: a revealed planet's fade-in (GalacticSceneBuilder::set_planet_fade).
    planet_fade_ = data.db.constants().get_float("GUI_Planet_Fade_Duration", planet_fade_);  // ledger: consumes GameConstants.GUI_Planet_Fade_Duration
    types_.build(data.types);
    models_ = std::make_unique<render::GalacticModels>(gpu.renderer, gpu.streamer.get(), gpu.cache.get(), data.files.get());
    portrait_models_ = std::make_unique<render::GalacticModels>(gpu.renderer, gpu.streamer.get(), gpu.cache.get(), data.files.get());
    portraits_ = std::make_unique<render::PlanetPortraits>(gpu.renderer, gpu.alloc, gpu.ring, *portrait_models_, types_);
    portraits_->set_scene(render::load_planet_scene_constants(game_constants(data)));  // #1246
    ropt.threads = gpu.serial_frames ? 1 : gpu.js->worker_count();
    ropt.space = true;     // background list = the galactic background scene
    ropt.galactic = true;  // no bloom / heat
    ropt.shadows = false;
    const ui::UiConstants uc = ui_constants(data);
    camera_ = ui::GalacticCameraController(uc.galactic, uc.strategic);
    corruption_ = render::load_galactic_corruption_settings(game_constants(data));
    pause_clock_ = render::load_galactic_pause_clock(game_constants(data));  // #727
    station_spin_ = render::load_galactic_station_spin(game_constants(data));  // #1245
#ifdef ALAMO_PARTICLES_HAVE_SIM
    pworld_ = std::make_unique<render::particles::ParticleWorld>(1u << 18);  // [port] capacity: corruption smoke only
    plib_ = std::make_unique<render::particles::ParticleLibrary>(data.files.get());
    plib_->set_job_system(gpu.js);
    render::particles::ParticleTextureSource tex = [&gpu](std::string_view n) { return gpu.cache->texture(n, assets::TextureRole::Color); };
    if (prender_.init(*gpu.ctx, gpu.alloc, gpu.up, *pworld_, std::move(tex), gpu.renderer.pipeline_cache_dir())) {
        prender_.set_job_system(gpu.js);
        prender_.set_sort_range(render::MapScene::kFar);
        pattach_ = std::make_unique<render::particles::ProxyAttachments>(*pworld_, *plib_);
    } else {
        std::fprintf(stderr, "galactic: particle renderer init failed - no corruption smoke\n");
    }
#endif
}

bool GalacticView::set_simplified_colors(const galactic::GalacticSim& sim, const render::SimplifiedColors& c) {
    const bool changed = c.on != simplified_.on;
    simplified_ = c;
    if (!changed || !builder_) return false;
    palette_ = render::make_galactic_palette(sim, colors_, local_, simplified_);
    builder_->options().simplified_colors = simplified_.on;
    builder_->options().friendly = render::route_friendly_players(sim, local_);
    return true;
}

void GalacticView::apply_palette(PaletteUpdate u) {
    simplified_ = u.simplified;
    palette_ = std::move(u.palette);
    if (!builder_) return;
    builder_->options().simplified_colors = simplified_.on;
    builder_->options().friendly = std::move(u.friendly);
}

void GalacticView::attach_from_info(const StartInfo& info) {
    palette_ = info.palette;
    local_ = info.local_player;
    builder_ = std::make_unique<render::GalacticSceneBuilder>(types_, style_, info.view_options);
    set_camera_bounds(info.bounds);
    camera_.set_look_at({info.start_look_at.x, info.start_look_at.y, 0.0f});
    buffer_.clear();
    pulses_.clear();
    route_owners_.clear();
}

void GalacticView::accept_published(std::shared_ptr<const render::GalacticSnapshot> snap, bool discontinuity) {
    if (!snap) return;
    if (discontinuity) buffer_.clear();
    buffer_.publish(std::move(snap));
}

void GalacticView::attach(const galactic::GalacticSim& sim, int32_t local_player) {
    palette_ = render::make_galactic_palette(sim, colors_, local_player, simplified_);
    render::GalacticViewOptions vo = render::galactic_view_options(sim);
    vo.viewpoint = local_player;
    vo.friendly = render::route_friendly_players(sim, local_player);
    vo.corruption_path = corruption_path_;
    vo.simplified_colors = simplified_.on;  // #468
    vo.rings = false;        // the game's planet ellipse is the HUD's g_planet_ring (C2_galactic_silent.png); the 3D ring is the viewer's
    local_ = local_player;
    builder_ = std::make_unique<render::GalacticSceneBuilder>(types_, style_, vo);
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (size_t i = 0; i < sim.map().planets.size(); ++i) {
        if (!(sim.map().planets.flags[i] & kPlanetHasPlanetBehavior)) continue;
        const Vec3& p = sim.map().planets.position[i];
        x0 = std::min(x0, p.x);
        y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x);
        y1 = std::max(y1, p.y);
    }
    if (x0 > x1) x0 = y0 = x1 = y1 = 0;
    set_camera_bounds({x0, y0, x1, y1});  // planet centres; galactic_input widens it to the planet spheres every frame
    // #1469: open on the player's campaign Home_Location when set, else GameConstants.Starting_Galactic_Camera_Position
    // (clamped to the galaxy bounds by set_look_at). Avoids jumping to the first owned planet in <Locations> row order.
    Vec3 look{camera_.constants().start_position.x, camera_.constants().start_position.y, 0.0f};
    const PlanetIndex home = sim.home_planet(local_player);
    if (home != kInvalidPlanet && home < sim.planets().size() && sim.planets()[home].is_planet) {
        const Vec3& hp = sim.planets()[home].position;
        look = {hp.x, hp.y, 0.0f};
    }
    camera_.set_look_at({look.x, look.y, 0.0f});
    buffer_.clear();
    pulses_.clear();  // #331 another galaxy: no light effect carries over
    route_owners_.clear();  // #1067 nothing remembered in another galaxy (0x3fd930 resets +0x9c to -1)
}

void GalacticView::capture(const sim::SimHost& host) {
    auto snap = std::make_shared<render::GalacticSnapshot>();
    if (!render::capture_galactic_snapshot(host, types_, palette_, *snap, jobs::make_parallel_for(*gpu_->simulation))) return;
    // Fog globes: planets the local player has not revealed (PlayerView) draw fogged.
    if (const galactic::GalacticSim* g = render::find_galactic_sim(host)) {
        render::apply_galactic_fog(*g, local_, *snap);
        render::apply_galactic_route_owners(*g, local_, *snap, route_owners_);  // #1067 lanes show only seen owners
    }
    buffer_.publish(std::move(snap));
}

void GalacticView::capture_session(const GameSession& session, const GalacticSessionCaptureInputs& in) {
    auto snap = std::make_shared<render::GalacticSnapshot>();
    if (!render::capture_galactic_snapshot(session.host(), types_, palette_, *snap, jobs::make_parallel_for(*gpu_->simulation))) return;
    if (const galactic::GalacticSim* g = render::find_galactic_sim(session.host())) {
        render::apply_galactic_fog(*g, local_, *snap);
        render::apply_galactic_route_owners(*g, local_, *snap, route_owners_);
        GalacticSessionCaptureInputs local_in = in;
        local_in.simplified_colors = simplified_.on;
        const auto simple = simplified_.on ? render::simplified_owner_colors(*g, local_, simplified_)
                                           : std::vector<std::optional<materials::float4>>{};
        auto to8 = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
        auto resolve_color = [this, g, &simple, to8](int32_t owner, bool text, render::GalacticRgba8& out) -> bool {
            const galactic::GalacticRules& rules = g->rules();
            uint32_t fi = rules.neutral_faction();
            if (owner >= 0 && static_cast<size_t>(owner) < g->players().size()) fi = g->players()[static_cast<size_t>(owner)].faction;
            if (fi >= rules.factions.size()) return false;
            materials::float4 c;
            const std::string_view name = rules.factions[fi].name;
            if (!(text ? render::faction_text_color(colors_, name, c) : render::faction_map_color(colors_, name, c))) return false;
            if (!text && owner >= 0 && simplified_.on && static_cast<size_t>(owner) < simple.size() && simple[static_cast<size_t>(owner)])
                c = *simple[static_cast<size_t>(owner)];
            out = {to8(c.x), to8(c.y), to8(c.z), 255};
            return true;
        };
        if (!local_in.faction_color) local_in.faction_color = resolve_color;
        if (!local_in.corrupt_side_color) {
            local_in.corrupt_side_color = [this, g, &resolve_color, to8](render::GalacticRgba8& out) -> bool {
                const std::string_view side = g->rules().constants.corrupt_side_name;
                for (size_t p = 0; p < g->players().size(); ++p)
                    if (const uint32_t f = g->players()[p].faction;
                        f < g->rules().factions.size() && ascii_iequals(g->rules().factions[f].name, side))
                        return resolve_color(static_cast<int32_t>(p), false, out);
                materials::float4 c;
                if (!render::faction_map_color(colors_, side, c)) return false;
                out = {to8(c.x), to8(c.y), to8(c.z), 255};
                return true;
            };
        }
        auto panels = std::make_shared<render::GalacticPanelSnapshot>();
        if (capture_galactic_session_panels(session, local_in, *panels)) snap->panels = std::move(panels);
    }
    buffer_.publish(std::move(snap));
}

void GalacticView::prepare(float alpha, double now_s, uint32_t selected_planet, const ui::CameraParams* cam) {
    models_->update();
    main.clear();
    background.clear();
    const render::GalacticSnapshotBuffer::Pair p = buffer_.latest();
    if (!p.curr || !builder_) return;
    render::interpolate_galactic(p.prev.get(), *p.curr, alpha, render::InterpMode::Smooth, frame_);  // alpha 1 = the current snapshot (Original)
    frame_.pause_anim_frames = pause_clock_.advance(now_s, paused_);  // #727 Animate_During_Galactic_Mode_Pause
    render::GalacticSelection sel;
    sel.planet = selected_planet ? static_cast<objects::ObjectId>(selected_planet) : objects::kNoObjectId;
    if (cam) {
        sel.eye = {cam->eye.x, cam->eye.y, cam->eye.z};
        sel.target = {cam->target.x, cam->target.y, cam->target.z};
        sel.up = {cam->up.x, cam->up.y, cam->up.z};
        sel.camera = true;
    }
    // #1027 the pending-battle planet's colour cycle, its phase from the moment of the banner (wall time).
    if (battle_planet_ != cycle_planet_) {
        cycle_planet_ = battle_planet_;
        cycle_t0_ = now_s;
    }
    if (battle_planet_ && now_s >= 0.0) {
        sel.cycle_planet = static_cast<objects::ObjectId>(battle_planet_);
        sel.cycle_phase = static_cast<float>((now_s - cycle_t0_) * static_cast<double>(cycle_speed_));
        sel.cycle_darken = cycle_darken_;
    }
    builder_->set_selection(sel);
    builder_->set_route_zoom(camera_.zoom_blend());  // FIXPASS_GALACTIC §3.3: route tint blend with the zoom
    {  // #1245 the close-up station spin: camera state 3 on the zoomed planet, when it has a starbase
        const double sdt = now_s >= 0.0 && spin_last_s_ >= 0.0 ? std::clamp(now_s - spin_last_s_, 0.0, 0.1) : 0.0;
        if (now_s >= 0.0) spin_last_s_ = now_s;
        const render::GalacticPlanetSnap* zp = nullptr;
        for (const render::GalacticPlanetSnap& q : frame_.planets)
            if (zoom_planet_ != objects::kNoObjectId && q.id == zoom_planet_) zp = &q;
        const bool close_up = camera_.zoom_state() == 3 && zp && zp->starbase != objects::kNoObjectId;
        builder_->set_station_spin(close_up ? zoom_planet_ : objects::kNoObjectId,
                                   station_spin_.advance(static_cast<float>(sdt), close_up));
    }
    if (now_s >= 0.0) {  // #331 the ability light effects (wall time); ended ones are dropped
        const float one[3] = {1.0f, 1.0f, 1.0f};
        float scratch[3];
        std::erase_if(pulses_, [&](const auto& e) { return !render::light_pulse_rgb(e.second, now_s, one, scratch); });
    }
    builder_->set_light_pulses(pulses_.empty() || now_s < 0.0 ? nullptr : &pulses_, now_s);
    builder_->set_planet_fade(now_s >= 0.0 ? planet_fade_ : 0.0f, now_s);  // #1244 (wall time)
    builder_->build(frame_, *models_, main, background);
    // Corruption smoke: kept alive by key; the particles advance on wall time (presentation only, the galactic map
    // animates while paused too [port]).
    corruption_fx_.clear();
    {  // #1215 the lines grow on the same wall-time step as the particles below
        const double line_dt = now_s >= 0.0 && last_frame_s_ >= 0.0 ? std::clamp(now_s - last_frame_s_, 0.0, 0.1) : 1.0 / 30.0;
        render::galactic_corruption_effects(frame_, corruption_, corruption_fx_, &corruption_lines_, static_cast<float>(line_dt));
    }
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (pattach_) {
        pattach_->begin();
        for (const render::GalacticCorruptionEffect& e : corruption_fx_) {
            if (!e.type) continue;
            const objects::TypeIndex t = types_.find(*e.type);
            if (!types_.valid(t) || types_[t].model.empty()) continue;
            render::particles::SystemPtr def = plib_->get(types_[t].model);
            if (!def) continue;
            pattach_->sync_effect(e.key, std::move(def), e.transform, 1.0f);
            pattach_->set_effect_layer(e.key, render::galactic_effect_layer(types_[t]));  // #733 In_Midground / In_Midforeground
            if (e.scalars) pattach_->set_effect_scalars(e.key, e.brightness, e.scale, e.energy);  // GRC 4.5 transition ramp
            if (e.line) pattach_->set_effect_line_shape(e.key, e.line_radius, e.line_length, e.line_fraction);  // 0x172df0
        }
        pattach_->end();
        // A particle object's lifetime ran out: its system stops spawning, its particles finish.
        timed_fx_.expire(p.curr->mode_frame, [this](uint64_t system) { pworld_->release(system); });
        const double dt = now_s >= 0.0 && last_frame_s_ >= 0.0 ? std::clamp(now_s - last_frame_s_, 0.0, 0.1) : 1.0 / 30.0;
        if (now_s >= 0.0) last_frame_s_ = now_s;
        pworld_->update(static_cast<float>(dt));
    }
#endif
}

bool GalacticView::spawn_planet_particle(std::string_view type, uint32_t planet, std::span<const std::string> bones,
                                         int32_t lifetime_frames, std::optional<int32_t> start_frame, bool lua) {
#ifdef ALAMO_PARTICLES_HAVE_SIM
    const auto snap = buffer_.latest().curr;
    if (!snap || !pworld_ || !plib_ || !builder_ || !models_ || type.empty() || planet == 0) return false;
    if (lifetime_frames <= 0) lifetime_frames = 30;
    // A request can arrive before the snapshot of its tick.
    const int32_t start = std::min(start_frame.value_or(snap->mode_frame), snap->mode_frame);
    if (!render::GalacticParticleLifetimes::alive(start, lifetime_frames, snap->mode_frame)) return false;
    const render::GalacticPlanetSnap* p = nullptr;
    for (const render::GalacticPlanetSnap& s : frame_.planets)
        if (s.id == static_cast<objects::ObjectId>(planet)) {
            p = &s;
            break;
        }
    const objects::TypeIndex t = types_.find(std::string(type));
    if (!p || !types_.valid(t) || types_[t].model.empty()) return false;
    render::particles::SystemPtr def = plib_->get(types_[t].model);
    if (!def) return false;
    // #1472: Lua Attach_Particle_Effect planet markers (TR Locked_Planet Scale_Factor 3.5, Display_Influence_N 1.5, etc.)
    // draw at their particle-file size in retail, not multiplied by Scale_Factor.
    const render::Mat3x4 m = lua && bones.empty() ? render::GalacticSceneBuilder::planet_lua_effect_transform(*p)
                                                  : builder_->planet_attach_transform(*p, *models_, bones, types_[t].scale);
    const render::particles::ParticleWorld::Handle h = pworld_->create(std::move(def), m);
    if (h == 0) return false;
    timed_fx_.start(h, start, lifetime_frames);
    return true;
#else
    (void)type, (void)planet, (void)bones, (void)lifetime_frames, (void)start_frame, (void)lua;
    return false;
#endif
}

void GalacticView::use_scene(GpuCore& gpu) {
    // --- OI render: the galactic light record from GameConstants; the planet-zoom lerp (STRATEGIC_GAPS §6.1,
    // 0x3c3bf0: intensity -> Galactic_Zoom_Light_Level, angles -> Galactic_Zoom_In_Light_Angle over GMC_ZoomTime of wall
    // time, linear in the progress) follows the camera's zoom blend: 0 zoomed out, p zooming in, 1 - p zooming out. ---
    gpu.renderer.set_lighting(render::galactic_lighting(galactic_light_settings(gpu.data && gpu.data->files ? gpu.data : nullptr),
                                                        camera_.zoom_blend()));
    // --- end OI render ---
    gpu.renderer.set_object_fade(-1.0f, -1.0f);  // legacy docs/re/SPACE_AND_OPEN.md B.8: no distance fade on the galactic map
#ifdef ALAMO_PARTICLES_HAVE_SIM
    // #1475: hide galactic map particle markers (influence/allies/padlock) during close-up planet view, matching overlay_fade.
    const bool show_particles = prender_.initialized() && camera_.zoom_blend() < 0.25f;
    gpu.renderer.set_scene_hook(show_particles ? &prender_ : nullptr);
#else
    gpu.renderer.set_scene_hook(nullptr);
#endif
}

void GalacticView::destroy() {
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (gpu_) {
        gpu_->ring.wait_idle();
        gpu_->ctx->wait_idle();
        gpu_->renderer.set_scene_hook(nullptr);
    }
    if (pattach_) pattach_->clear();
    pattach_.reset();
    if (prender_.initialized()) prender_.shutdown();
    plib_.reset();
    pworld_.reset();
#endif
    timed_fx_.clear();  // their systems went with the world
    pulses_.clear();
    if (models_) models_->destroy();
    models_.reset();
    if (portraits_) portraits_->destroy();  // before its models
    portraits_.reset();
    if (portrait_models_) portrait_models_->destroy();
    portrait_models_.reset();
    builder_.reset();
    buffer_.clear();
}

void GalacticView::record_portraits(rhi::Frame& frame, VkCommandBuffer cmd) {
    if (!portraits_ || !portrait_models_) return;
    portrait_models_->update();
    portraits_->record(frame, cmd);
}

ui::CameraParams GalacticView::camera_params(uint32_t w, uint32_t h) const {
    ui::CameraParams p = camera_.params(static_cast<float>(w) / static_cast<float>(std::max(1u, h)));
    p.zfar = std::max(p.zfar, p.distance * 2.5f);
    return p;
}

float GalacticView::planet_radius(objects::TypeIndex t) const { return builder_ ? builder_->planet_radius(t) : render::kPlanetSphereRadius; }

Vec3 GalacticView::fleet_position(const render::GalacticFleetSnap& f) const {
    return builder_ ? builder_->fleet_draw_position(f, frame_.planets) : f.position;
}

std::vector<ui::PickSphere> GalacticView::pick_items() const {
    std::vector<ui::PickSphere> out;
    for (const render::GalacticPlanetSnap& p : frame_.planets) {
        if (!(p.flags & render::kGalPlanet) || (p.flags & render::kGalHidden) || p.id == objects::kNoObjectId) continue;
        ui::PickSphere s;
        s.id = static_cast<uint32_t>(p.id);
        s.center = {p.position.x, p.position.y, p.position.z};
        s.radius = planet_radius(p.type);
        s.owner = p.owner;
        s.kind = ui::PickKind::Planet;
        out.push_back(s);
    }
    // GALAXY_MAP_PRESENTATION §2: only fleets in transit are drawn (and picked); orbiting fleets are the HUD's planet
    // fleet buttons.
    for (const render::GalacticFleetSnap& f : frame_.fleets) {
        if (!render::GalacticSceneBuilder::fleet_in_transit(f, frame_.planets.size())) continue;
        const Vec3 c = fleet_position(f);
        ui::PickSphere s;
        s.id = static_cast<uint32_t>(f.id);
        s.center = {c.x, c.y, c.z};
        s.radius = 2.5f;  // [port] fleet pick radius (model ~3 units long)
        s.owner = f.owner;
        s.kind = ui::PickKind::Fleet;
        out.push_back(s);
    }
    return out;
}

uint32_t GalacticView::fleet_planet_id(uint32_t fleet_id) const {
    for (const render::GalacticFleetSnap& f : frame_.fleets)
        if (static_cast<uint32_t>(f.id) == fleet_id) {
            if (f.planet == kInvalidPlanet || f.planet >= frame_.planets.size()) return 0;
            const objects::ObjectId p = frame_.planets[f.planet].id;
            return p == objects::kNoObjectId ? 0 : static_cast<uint32_t>(p);
        }
    return 0;
}

bool GalacticView::settled() const { return models_ && models_->all_finished(); }

ProfileSceneStats GalacticView::profile_stats() const {
    ProfileSceneStats s;
    s.units = static_cast<uint32_t>(frame_.planets.size() + frame_.fleets.size());
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (pworld_) s.particles = pworld_->stats().live_particles;
    if (prender_.initialized()) s.pending_assets += prender_.last_stats().textures_pending;
#endif
    if (!settled()) s.pending_assets += 1u;
    return s;
}

// ------------------------------------------------------------------------------------------------ battle
bool BattleView::capture_start_info(const GameSession& session, StartInfo& out, std::string* err) {
    const sim::TacticalBattle* b = session.battle();
    const sim::TacticalMode* tm = session.host().modes().top_tactical();
    if (!b || !tm) {
        if (err) *err = "no battle running";
        return false;
    }
    const sim::LiveBattleReadView view(*b);
    out = {};
    out.local_player = session.local_player();
    out.space = tm->kind() == objects::ModeKind::Space;
    out.standalone = session.spec().kind == SessionKind::Skirmish;
    const sim::StorySession* story = session.host().story();
    out.skirmish_rules = !out.standalone && story && story->tutorial().skirmish_rules;
    out.fleet_groups_option = session.spec().fleet_groups;
    out.terrain_env_count = view.map().info.counts[4];
    out.terrain_type = view.terrain_type();
    out.env_wanted = view.environment_index();
    out.skirmish_map = session.spec().skirmish_map;
    out.skirmish_colors = out.standalone ? session.spec().skirmish.colors : std::vector<uint8_t>{};
    if (const auto* galaxy = session.galaxy()) {
        const auto& rules = galaxy->rules();
        out.neutral_faction = rules.neutral_faction();
        const auto parse_rgba = [](std::string_view text, ui::Rgba8 fallback) {
            ui::Rgba8 c = fallback;
            (void)ui::parse_rgba8(text, c);
            return c;
        };
        if (out.neutral_faction < rules.factions.size()) {
            out.radar_neutral_color = parse_rgba(rules.factions[out.neutral_faction].xml_text("Color"), out.radar_neutral_color);
        }
        const auto& players = galaxy->players();
        out.owner_factions.reserve(players.size());
        out.player_factions.reserve(players.size());
        out.selection_colors.reserve(players.size());
        out.space_selection_blobs.reserve(players.size());
        out.land_selection_blobs.reserve(players.size());
        out.land_garrison_selection_blobs.reserve(players.size());
        for (size_t pi = 0; pi < players.size(); ++pi) {
            const uint32_t fi = players[pi].faction;
            out.owner_factions.push_back(fi);
            if (fi < rules.factions.size()) {
                const galactic::FactionRules& fr = rules.factions[fi];
                out.player_factions.push_back(fr.name);
                out.selection_colors.push_back(parse_rgba(fr.xml_text("Selection_Blob_RGBA"), {255, 255, 255, 255}));
                out.space_selection_blobs.push_back(fr.space_selection_blob);
                out.land_selection_blobs.push_back(fr.land_selection_blob);
                out.land_garrison_selection_blobs.push_back(fr.land_garrison_selection_blob);
                if (static_cast<int32_t>(pi) == out.local_player) {
                    out.local_faction = fr.name;
                    out.faction_icon = space_weapon_faction_icon(fr.name);
                    out.local_drag_color = parse_rgba(fr.xml_text("Color"), out.local_drag_color);
                }
            } else {
                out.player_factions.emplace_back();
                out.selection_colors.push_back({255, 255, 255, 255});
                out.space_selection_blobs.emplace_back();
                out.land_selection_blobs.emplace_back();
                out.land_garrison_selection_blobs.emplace_back();
            }
        }
        if (const auto* req = view.battle_request(); req && req->info.planet < galaxy->planets().size()) {
            out.battle_planet_type = galaxy->planets()[req->info.planet].type;
            if (req->info.planet < galaxy->map().planets.name.size())
                out.battle_planet_map_name = galaxy->map().planets.name[req->info.planet];
        }
    }
    if (out.space) {
        const auto fields = view.space_fields();
        out.space_fields.assign(fields.begin(), fields.end());
        const objects::ObjectStore& st = tm->primary();
        out.space_field_objects.reserve(fields.size());
        for (const tactical::abilities::SpaceField& f : fields) {
            const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(f.id));
            if (!st.exists(h)) continue;
            const auto pos = st.position(h);
            out.space_field_objects.push_back({static_cast<int32_t>(f.id), st.type(h), pos.x, pos.y});
        }
    } else {
        out.land_terrain_material = view.map().terrain.material;
        const tactical::movement::PassabilityGrid& grid = view.passability();
        out.land_passability.width = grid.width();
        out.land_passability.height = grid.height();
        const auto eff = grid.effective_values();
        out.land_passability.effective.assign(eff.begin(), eff.end());
    }
    out.map = out.standalone ? session.spec().skirmish_map : view.battle_request()->map;
    out.bounds = tm->bounds();
    out.start_look_at = view.start_look_at(*tm, out.local_player);
    return true;
}

bool BattleView::start(GpuCore& gpu, const GameData& data, const GameSession& session, uint32_t width, uint32_t height, std::string* err,
                       std::span<const ui::HudTypeInfo> hud_types, const ui::HudConstants* hud_consts) {
    StartInfo info;
    if (!capture_start_info(session, info, err)) return false;
    std::span<const uint8_t> land_mat;
    if (!info.space && session.battle()) {
        const sim::LiveBattleReadView view(*session.battle());
        land_mat = view.map().terrain.material;
    }
    return start_from_info(gpu, data, info, width, height, err, land_mat, hud_types, hud_consts);
}

bool BattleView::start_from_info(GpuCore& gpu, const GameData& data, const StartInfo& info, uint32_t width, uint32_t height,
                                 std::string* err, std::span<const uint8_t> land_material,
                                 std::span<const ui::HudTypeInfo> hud_types, const ui::HudConstants* hud_consts) {
    gpu_ = &gpu;
    types_ = &data.types;
    start_info_ = info;
    auto mutable_table = std::make_shared<render::SnapshotTypeTable>();
    {  // #733 Land_Terrain_Model_Mapping: the map's environment (TerrainType, map info count 4: Temperate .. Urban)
        static constexpr const char* kEnv[] = {"Temperate", "Arctic", "Desert", "Forest", "Swamp", "Volcanic", "Urban"};
        const uint32_t e = info.terrain_env_count;
        const std::string_view env = !start_info_.space && e < std::size(kEnv) ? std::string_view(kEnv[e]) : std::string_view();
        mutable_table->build(data.types, start_info_.space ? objects::ModeKind::Space : objects::ModeKind::Land, gpu.resolver.get(), env);
    }
    mutable_table->set_owner_colours(info.skirmish_colors);  // p4uia t02
    mutable_table->set_faction_hulls(!info.standalone && !info.skirmish_rules);  // #2189
    const std::vector<uint32_t>& factions = info.owner_factions;
    if (!factions.empty()) mutable_table->set_owner_factions(factions);
    const std::string& map = info.map;
    scene_ = std::make_unique<render::MapScene>();
    scene_->set_objects_enabled(false);  // the battle's objects replace the placements
    scene_->set_runtime_decals_enabled(!start_info_.space);
    std::string e;
    bool ok = scene_->load(*data.files, map, gpu.resolver.get(), jobs::make_parallel_for(*gpu.js), &e);
    // #1344: the battle's map load repainted its terrain copy (TERRAIN_TEXTURE_MODIFICATION, 0x1341e0); the scene takes
    // those bytes before start() uploads the terrain, so the patches show the repaint from the first frame.
    const std::span<const uint8_t> effective_land_material =
        !land_material.empty() ? land_material : std::span<const uint8_t>(info.land_terrain_material);
    if (ok && !start_info_.space && !effective_land_material.empty() &&
        !scene_->apply_terrain_material(effective_land_material, jobs::make_parallel_for(*gpu.js), &e) && !e.empty())
        ok = false;
    // cu8g t02 (CU8G_T02_ENV_PICK_RE §1 / §2): the battle's environment (the map-load pick; a loaded save: the map's start
    // index) before start(), which applies its lighting, clouds and skydomes.
    env_wanted_ = info.env_wanted;
    if (ok) scene_->set_environment(env_wanted_);
    if (!ok || !scene_->start(gpu.renderer, *gpu.streamer, *gpu.cache, {}, &e)) {
        if (err) *err = "battle map " + map + ": " + e;
        scene_.reset();
        return false;
    }
    if (start_info_.space) mutable_table->omit_skydomes(scene_->lighting().skydome);
    table_ = std::move(mutable_table);
    builder_ = std::make_unique<render::SimInstanceBuilder>(*table_, gpu.resolver.get());
    composer_.configure(*builder_, data.db.constants(), factions, [&data](uint32_t index, std::string_view tag) {
        if (index >= data.rules.factions.size()) return std::string_view{};
        return data.rules.factions[index].xml_text(tag);
    });
    ropt = render::RecordOptions{};
    ropt.threads = gpu.serial_frames ? 1 : gpu.js->worker_count();
    scene_->apply(ropt);
    // weather presentation state and the blob shadows' material table (the scene's ShadowBlobMaterials).
    weather_ = {};
    bombard_.clear();  // #314 no bombardment light outlives its battle
    lightning_ = render::LightningFlash{};
    have_last_prepare_ = false;
    weather_fx_ = 0;
    weather_fx_name_.clear();
    composer_.shadows.set_materials(scene_->blob_materials());
    composer_.shadow_blobs.clear();
    models_ = std::make_unique<render::StreamedSimModels>(*table_, *gpu.streamer);
    // #1906 (04a): all appearance callbacks read strictly from active_appearance_ (pinned from the held
    // PublishedSnapshot for this frame) — zero callbacks retain GameSession, TacticalBattle or AnimWorld.
    active_appearance_.reset();
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
    pose_fn_ = [this](objects::ObjectId id, const render::GpuModel& m) {
        if (!m.asset || !active_appearance_ || !active_appearance_->anim_poses) return std::span<const render::Mat3x4>{};
        return static_cast<const render::AnimPoseCache*>(active_appearance_->anim_poses.get())
            ->pose(id, m.asset->skeleton.size());
    };
    builder_->set_pose_source(pose_fn_);
    builder_->set_visibility_source([this](objects::ObjectId id, const render::GpuModel& m) {
        if (!m.asset || !active_appearance_ || !active_appearance_->anim_poses) return std::span<const uint8_t>{};
        return static_cast<const render::AnimPoseCache*>(active_appearance_->anim_poses.get())
            ->visibility(id, m.asset->skeleton.size());
    });
#endif
    builder_->set_hidden_mesh_source([this](objects::ObjectId id) -> std::span<const std::string> {
        return active_appearance_ ? active_appearance_->hidden_sub_objects(id) : std::span<const std::string>{};
    });
    builder_->set_hidden_proxy_source([this](objects::ObjectId id) -> std::string_view {
        return active_appearance_ ? active_appearance_->hidden_proxy(id) : std::string_view{};
    });
    builder_->set_emitter_source([this](objects::ObjectId id) {
        if (!active_appearance_) return render::SimInstanceBuilder::EmitterOverride{};
        const auto ov = active_appearance_->emitter_override(id);
        return render::SimInstanceBuilder::EmitterOverride{ov.show, ov.hide};
    });
#ifdef ALAMO_PARTICLES_HAVE_SIM
    pworld_ = std::make_unique<render::particles::ParticleWorld>(1u << 21);
    if (!gpu.serial_frames && gpu.js) pworld_->set_parallel(jobs::make_parallel_for(*gpu.js));  // the systems' steps across the pool
    plib_ = std::make_unique<render::particles::ParticleLibrary>(data.files.get());
    plib_->set_job_system(gpu.js);
    render::particles::ParticleTextureSource tex = [&gpu](std::string_view n) { return gpu.cache->texture(n, assets::TextureRole::Color); };
    if (!prender_.init(*gpu.ctx, gpu.alloc, gpu.up, *pworld_, std::move(tex), gpu.renderer.pipeline_cache_dir())) {
        if (err) *err = "particle renderer init failed";
        return false;
    }
    prender_.set_job_system(gpu.js);
    prender_.set_sort_range(render::MapScene::kFar);
    // cu8f t05 (CU8F_T03_T05_RE §2.2): the scene wind at map load (land: the active environment's, space: zero); cu8g t03:
    // rewritten by apply_environment after Set_New_Environment.
    prender_.set_wind(scene_->scene_wind());
    // the land terrain's height grid for the particles' ground behaviour (space: none).
    if (!start_info_.space) {
        const terrain::Terrain& t = scene_->map().terrain;
        std::vector<float> h(static_cast<size_t>(t.width) * t.height);
        for (uint32_t y = 0; y < t.height; ++y)
            for (uint32_t x = 0; x < t.width; ++x) h[static_cast<size_t>(y) * t.width + x] = t.height_at(x, y);
        if (!prender_.set_terrain(h, t.width, t.height, terrain::kVertexSpacing))
            std::fprintf(stderr, "battle: particle ground test off (terrain upload failed)\n");
    }
    pattach_ = std::make_unique<render::particles::ProxyAttachments>(*pworld_, *plib_);
#endif
    // R5: fog colours (GameConstants), land decorations (tracks, scorch marks).
    {
        render::FogColors fc;
        render::parse_fog_colors(game_constants(data), fc);
        fog_.set_colors(fc);
        scene_->world().set_space_fow_height(fc.space_fow_height);  // #734 SpaceFOWHeight
    }
    // --- R3/R5 render: decorations on every map (space: no terrain - only spin-away explosions) ---
    surface_fx_.load(*data.files);
    decorations_ = std::make_unique<render::SimDecorations>(surface_fx_, *table_, start_info_.space ? nullptr : &scene_->map().terrain);
    decorations_->set_bone_source(render::model_bone_source(*table_, *models_, pose_fn_ ? &pose_fn_ : nullptr));
    // --- end R3/R5 render ---
    // --- R5 render: ability beams (ABILITY_VISUALS 2 / 4): GameConstants fallbacks, LightningEffectTypes, per-special styles ---
    {
        render::BeamConstants beam_gc;
        render::parse_beam_constants(game_constants(data), beam_gc);
        auto mutable_beams = std::make_shared<render::BeamStyleTable>();
        mutable_beams->build(data.types, beam_gc);
        beam_styles_ = std::move(mutable_beams);
        render::LightningLibrary lightning = render::LightningLibrary::builtin();
        std::vector<uint8_t> xml;
        if (data.files->read("Data\\XML\\LightningEffectTypes.xml", xml)) lightning.load(xml);
        const render::TextureSource beam_tex = [&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); };
        beams_on_ = gpu.renderer.init_beams(beam_tex, &lightning);
        beam_bone_ = render::model_bone_source(*table_, *models_, pose_fn_ ? &pose_fn_ : nullptr);
    }
    // --- end R5 render ---
    // Laser projectiles (Projectile_Custom_Render 1 / 2, legacy docs/re/PROJECTILE_NEBULA_DRAW.md 1): procedural beams / kites.
    {
        render::parse_laser_constants(game_constants(data), laser_k_);
        if (!gpu.renderer.init_lasers([&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); }))
            std::fprintf(stderr, "battle: laser projectiles not drawn (PrimAdditive / textures unavailable)\n");
    }
    // Lens flares (LensFlares.xml; the star domes' LENSFLARE0 proxies, docs/re/LENS_FLARES_AND_LIGHT_SOURCES.md 1).
    {
        render::LensFlareLibrary flares;
        std::vector<uint8_t> xml;
        if (data.files->read("Data\\XML\\LensFlares.xml", xml)) flares.load(xml);
        if (flares.size() > 0 &&
            !gpu.renderer.init_lens_flares([&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); }, flares))
            std::fprintf(stderr, "battle: lens flares not drawn (PrimAdditive / texture unavailable)\n");
    }
    // --- R3/R5 render: T6 scene models (hardpoint Model_To_Attach idle clips) ---
    scene_anim_ = std::make_unique<render::SceneModelAnimator>(data.files.get());
    scene_anim_->set_job_system(gpu.js);
    builder_->set_attachment_pose_source(
        [this](const render::GpuModel& m, uint64_t tick) { return scene_anim_->pose(m, tick); });
    // --- end R3/R5 render ---
    // Camera: TacticalCameras.xml Land_Mode / Space_Mode, bounds = the mode's playable box, look at the battle's start point
    // (TacticalBattle::start_look_at, #72 t01: a local space defender's station marker, else the local units).
    {
        std::vector<ui::TacticalCameraConstants> cams;
        const data::XmlDocument doc = read_xml(*data.files, "Data\\XML\\TacticalCameras.xml");
        if (doc.ok()) ui::parse_tactical_cameras(doc.root(), cams);
        const ui::UiConstants uc = ui_constants(data);
        // #734 *_Tactical_Camera_Locked false: the Unlocked record (0x2cee30)
        const std::string_view cam_name = ui::tactical_camera_name(start_info_.space, uc);
        const ui::TacticalCameraConstants* c = ui::find_camera(cams, cam_name);
        camera_ = ui::TacticalCameraController(c                        ? *c
                                               : cam_name == "Unlocked" ? ui::unlocked_defaults()
                                               : start_info_.space                 ? ui::space_mode_defaults()
                                                                        : ui::land_mode_defaults(),
                                               uc.tactical);
        camera_.set_land_mode(!start_info_.space);  // #297: the view-dependent look-at bound and the terrain clearance
        const tactical::Aabb& bb = info.bounds;
        if (bb.max.x - bb.min.x < 1.0e5f) camera_.set_bounds({bb.min.x, bb.min.y, bb.max.x, bb.max.y});
        if (!start_info_.space) {  // land: the look-at follows the terrain (P1)
            const terrain::MapData* m = &scene_->map();
            camera_.set_terrain_height([m](float x, float y) { return m->terrain.sample_height(x, y); });
        }
        // #47 t11 (legacy docs/re/P1_CAMERA_INPUT.md 4.4, map loaders 0x3b8cd0 / 0x4d80b0 [H]): the map's own look-at
        // (the origin without one), clamped, is the Home key's look-at.
        float home[3] = {0.0f, 0.0f, 0.0f};
        (void)scene_->map().camera_look_at(home);
        camera_.set_home({home[0], home[1], home[2]});
        camera_.set_look_at({info.start_look_at.x, info.start_look_at.y, info.start_look_at.z});
    }
    // Selection circles (legacy docs/re/UI.md 1.3): the ShadowBlobMaterials table; each blob's model is uploaded on first use
    // (selection_model). Fallback for an unknown / empty name: the first Selection* material, else entry 0.
    {
        blob_mats_ = terrain::builtin_blob_materials();
        std::vector<uint8_t> xml;
        if (data.files->read("Data\\XML\\ShadowBlobMaterials.xml", xml)) terrain::parse_shadow_blob_materials(xml, blob_mats_);
        jam_models_.set_materials(blob_mats_);  // R5 sensor jamming blobs use the same ShadowBlobMaterials table
        blob_fallback_ = blob_mats_.empty() ? UINT32_MAX : 0u;
        for (size_t i = 0; i < blob_mats_.size(); ++i)
            if (blob_mats_[i].name.find("Selection") != std::string::npos || blob_mats_[i].name.find("selection") != std::string::npos) {
                blob_fallback_ = static_cast<uint32_t>(i);
                break;
            }
        sel_models_.clear();
    }
    (void)width;
    (void)height;
    exchange_.clear();
    effect_cursor_.reset();
    active_frame_ = {};
    reinforce_overlay_.sync.reset();
    reinforce_overlay_.mask.reset();
    BattleCaptureConfig cap_cfg;
    cap_cfg.table = table_;
    cap_cfg.beam_styles = beam_styles_;
    cap_cfg.types = types_;
    cap_cfg.local_player = start_info_.local_player;
    cap_cfg.space = start_info_.space;
    cap_cfg.standalone = start_info_.standalone;
    cap_cfg.fleet_groups_option = start_info_.fleet_groups_option;
    cap_cfg.faction_icon = start_info_.faction_icon;
    cap_cfg.status_bones = status_bones_;
    cap_cfg.target_poses = target_poses_;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    cap_cfg.hud_types = hud_types;
    cap_cfg.hud_consts = hud_consts;
#else
    (void)hud_types;
    (void)hud_consts;
#endif
    capture_ = std::make_unique<BattleCapture>(std::move(cap_cfg));
    captured_any_ = false;
    pending_ticks_ = 0;
    stats_ = {};
    return true;
}

void BattleView::set_owner_display_colors(std::vector<std::optional<materials::float4>> c) {
    const auto same_colors = [](const std::vector<std::optional<materials::float4>>& a,
                                const std::vector<std::optional<materials::float4>>& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (a[i].has_value() != b[i].has_value()) return false;
            if (a[i] && (a[i]->x != b[i]->x || a[i]->y != b[i]->y || a[i]->z != b[i]->z || a[i]->w != b[i]->w))
                return false;
        }
        return true;
    };
    if (table_ && same_colors(table_->owner_display_colors(), c)) return;
    auto next = std::make_shared<render::SnapshotTypeTable>(table_ ? *table_ : render::SnapshotTypeTable{});
    next->set_owner_display_colors(std::move(c));
    table_ = std::move(next);
    if (capture_) capture_->set_table(table_);
    if (builder_) builder_->set_table(*table_);
    if (models_) models_->set_table(*table_);
    if (decorations_) {
        decorations_->set_table(*table_);
        if (models_) decorations_->set_bone_source(render::model_bone_source(*table_, *models_, pose_fn_ ? &pose_fn_ : nullptr));
    }
    if (beams_on_ && models_) beam_bone_ = render::model_bone_source(*table_, *models_, pose_fn_ ? &pose_fn_ : nullptr);
}

bool BattleView::spawn_move_ack(std::string_view type, ui::Vec3 p, float scale, bool normal) {
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (!pworld_ || !plib_ || type.empty()) return false;
    std::string model(type);  // a particle file name when no type of that name exists
    if (const objects::TypeIndex t = table_->find(type); t != objects::kNone && table_->valid(t))
        model = (*table_)[t].model;
    if (model.empty()) return false;
    render::particles::SystemPtr def = plib_->get(model);
    if (!def) return false;
    render::Mat3x4 m;
    for (int i = 0; i < 3; ++i) m.m[i][i] = scale;
    m.m[0][3] = p.x;
    m.m[1][3] = p.y;
    m.m[2][3] = p.z;
    const render::particles::ParticleWorld::Handle h = pworld_->create(std::move(def), m);
    if (h == 0) return false;
    std::erase_if(acks_, [this](const MoveAckFx& a) { return !pworld_->valid(a.handle); });
    acks_.push_back({h, p, normal});
    return true;
#else
    (void)type, (void)p, (void)scale, (void)normal;
    return false;
#endif
}

void BattleView::preload_move_acks(std::span<const std::string> types) {
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (!plib_) return;
    for (const std::string& type : types) {
        if (type.empty()) continue;
        std::string model(type);
        if (const objects::TypeIndex t = table_->find(type); t != objects::kNone && table_->valid(t))
            model = (*table_)[t].model;
        if (!model.empty()) (void)plib_->get(model);
    }
#else
    (void)types;
#endif
}

bool BattleView::kill_nearest_move_ack(ui::Vec3 p) {
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (!pworld_) return false;
    std::erase_if(acks_, [this](const MoveAckFx& a) { return !pworld_->valid(a.handle); });
    size_t best = acks_.size();
    float best_d = 0.0f;
    for (size_t i = 0; i < acks_.size(); ++i) {
        if (!acks_[i].normal) continue;
        const float dx = acks_[i].p.x - p.x, dy = acks_[i].p.y - p.y, dz = acks_[i].p.z - p.z;
        const float d = dx * dx + dy * dy + dz * dz;
        if (best == acks_.size() || d < best_d) best = i, best_d = d;
    }
    if (best == acks_.size()) return false;
    pworld_->set_visible(acks_[best].handle, false);  // silently: no lingering particles shown
    pworld_->release(acks_[best].handle);
    acks_.erase(acks_.begin() + static_cast<std::ptrdiff_t>(best));
    return true;
#else
    (void)p;
    return false;
#endif
}

void BattleView::stop(GpuCore& gpu) {
    overlays_ = nullptr;
    acks_.clear();
    capture_.reset();
    weather_ = {};
    bombard_.clear();  // #314 no bombardment light outlives its battle
    weather_fx_ = 0;  // the particle world goes below
    weather_fx_name_.clear();
    composer_.shadow_blobs.clear();
    gpu.ring.wait_idle();
    gpu.ctx->wait_idle();
    // #1932 (15b): retire streaming/scene generations before tearing down battle resources so late
    // background completions from the outgoing battle are discarded cleanly.
    gpu.renderer.retire_scene_generation();
    if (gpu.streamer) gpu.streamer->retire_generation();
    if (scene_anim_) scene_anim_->retire_generation();
    gpu.renderer.set_scene_hook(nullptr);
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (pattach_) pattach_->clear();
    pattach_.reset();
    if (prender_.initialized()) prender_.shutdown();
    plib_.reset();
    pworld_.reset();
#endif
    decorations_.reset();
    scene_anim_.reset();  // R3/R5 render
    jam_models_.shutdown(gpu.renderer);
    gpu.renderer.release_beams();  // R5: no beams outside battles (GPU idle above)
    gpu.renderer.set_lasers({});   // no bolts outside battles
    beams_on_ = false;
    beam_bone_ = nullptr;
    beam_styles_ = std::make_shared<render::BeamStyleTable>();
    for (const std::unique_ptr<SelectionModel>& m : sel_models_)
        gpu.renderer.destroy_model(m->model);  // a failed upload may have left part of the model
    sel_models_.clear();
    if (scene_) scene_->stop(gpu.renderer);
    gpu.renderer.set_world(nullptr);
    scene_.reset();
    models_.reset();
    builder_.reset();
    active_appearance_.reset();
    active_frame_ = {};
    exchange_.clear();
    effect_cursor_.reset();
    reinforce_overlay_.sync.reset();
    reinforce_overlay_.mask.reset();
    composer_ = {};
    main.clear();
    sky.clear();
    bg_.clear();
    gpu.renderer.collect_released();
}

BattleCaptureInput BattleView::make_capture_input(bool capture_full_hud) const {
    BattleCaptureInput in;
    in.fog_reinforce = false;  // #1917 (07a): overlay mask is cached on main from PublishedReinforceOverlay
    in.fog_master = fog_master_;
    in.fog_distance = fog_distance_;
    in.fow_render_hidden = fow_render_hidden_;
    in.capture_full_hud = capture_full_hud;
    return in;
}

void BattleView::record_capture_stats(const BattleCaptureOutput& res) {
    stats_.corpses += res.corpses_added;
    stats_.muzzles += res.muzzles;
    if (captured_any_ && res.tick > last_tick_) pending_ticks_ += static_cast<uint32_t>(res.tick - last_tick_);
    captured_any_ = true;
    last_tick_ = res.tick;
    stats_.objects = res.objects;
    stats_.effects = res.effects;
    stats_.fog = res.fog;
    stats_.last_copy_bytes = res.copy_bytes;
    stats_.last_copy_ms = res.copy_ms;
}

void BattleView::capture(const GameSession& session, bool capture_full_hud) {
    (void)capture_tick(session, false, capture_full_hud);
}

BattleCaptureOutput BattleView::capture_tick(const GameSession& session, bool show_path_lines, bool capture_full_hud) {
    BattleCaptureOutput res;
    if (!capture_ || !gpu_ || !gpu_->simulation) return res;
    BattleCaptureInput in = make_capture_input(capture_full_hud);
    in.show_path_lines = show_path_lines;
    res = capture_->capture(session, *gpu_->simulation, exchange_, in);
    if (res.published) record_capture_stats(res);
    return res;
}

#ifdef ALAMO_GAME_HAVE_CONTROLS
BattleCaptureOutput BattleView::capture_with_hud(const GameSession& session, const TacticalHudView& hud_view) {
    BattleCaptureOutput res;
    if (!capture_ || !gpu_ || !gpu_->simulation) return res;
    BattleCaptureInput in = make_capture_input(false);
    in.hud_view = &hud_view;
    res = capture_->capture(session, *gpu_->simulation, exchange_, in);
    if (res.published) record_capture_stats(res);
    return res;
}
#endif

void BattleView::accept_published(const BattleCaptureOutput& res) {
    if (!res.published || !res.snapshot) return;
    exchange_.publish(*res.snapshot, res.events);
    record_capture_stats(res);
}

void BattleView::drain_minimized() {
    (void)effect_cursor_.drain_without_draw(exchange_, /*acknowledge=*/true);
}

void BattleView::prepare(GpuCore& gpu, float alpha) {
    gpu.streamer->update();
    main.clear();
    sky.clear();
    bg_.clear();
    const render::SnapshotExchange::Pair held = active_frame_.curr ? active_frame_ : exchange_.acquire();
    active_appearance_ = held.curr ? held.curr->appearance : nullptr;
    if (active_appearance_) {
        env_wanted_ = active_appearance_->environment_index;
        weather_ = active_appearance_->weather;
    }
    const render::SnapshotBuffer::Pair p = held.snapshots();
    if (p.curr && scene_) {
        const render::SnapshotTypeTable& tbl = held.curr && held.curr->table ? *held.curr->table : *table_;
        const render::BeamStyleTable& beams_tbl =
            held.curr && held.curr->beam_styles ? *held.curr->beam_styles : *beam_styles_;
        composer_.sample(p, alpha);  // alpha 1 = the current snapshot (Original)
        // #1911 (04b): consume ordered one-tick transient effects strictly up to the acquired cursor.
        const render::ConsumedTransientEffects consumed_fx = effect_cursor_.consume(exchange_, held.event_cursor, /*acknowledge=*/true);
        render::apply_transient_effects_to_frame(composer_.frame, consumed_fx);
#ifdef ALAMO_PARTICLES_HAVE_SIM
        // #733 WIND_DISTURBANCE: the latest tick's records push the particles of 0x31 + 0x44 emitters.
        if (prender_.initialized()) prender_.set_wind_disturbances(render::wind_disturbances(p.prev.get(), *p.curr, tbl));
#endif
        models_->request(composer_.frame);
        if (blocking_models_ != Blocking::Off) gpu.streamer->finish_pending();
        if (blocking_models_ == Blocking::FirstFrame) blocking_models_ = Blocking::Off;
        const auto lasers = composer_.instances({start_info_.space, shadow_detail_, hover_, overlays_->now, overlays_->pulses, waypoint_flags_, overlays_->drop_models},
                            *builder_, *models_, tbl, beam_bone_, main, bg_, istats_);
        stats_.drawn = istats_.drawn;
        stats_.fog_hidden = istats_.fog_hidden;
        // --- R3/R5 render: decorations first (their footprint puffs / wakes join the particle pass) ---
        if (decorations_) {
            decorations_->update(composer_.frame);
            decorations_->apply(scene_->world());
            stats_.decals = decorations_->stats().scorch_spawned;
        }
        // --- end R3/R5 render ---
        // R5 ability beams: the frame's tractor / energy / super laser / zap records with world endpoints (render pass: transparent bucket)
        if (beams_on_) {
            const auto beams = composer_.beams(composer_.frame, beams_tbl, beam_bone_, script_beams_);
            gpu.renderer.set_beams(beams, p.curr->tick);
            if (gpu.renderer.waypoint_texture() != overlays_->waypoint_texture && !overlays_->waypoint_texture.empty())
                gpu.renderer.set_waypoint_texture(overlays_->waypoint_texture);  // #734
            gpu.renderer.set_waypoint_lines(waypoint_lines_);  // #319
        }
        gpu.renderer.set_lasers(lasers, laser_k_);  // the frame's laser projectiles (Transparent bucket, main scene)
        stats_.lasers_peak = std::max(stats_.lasers_peak, static_cast<uint32_t>(lasers.size()));
        stats_.model_projectiles_peak = std::max(stats_.model_projectiles_peak, istats_.projectiles_drawn - istats_.projectiles_lasers);
#ifdef ALAMO_PARTICLES_HAVE_SIM
        if (pattach_) {
            // the frame's world effects (Base_Shield_Penetration_Particle) join the decoration effects.
            std::span<const render::SimWorldEffect> world =
                decorations_ ? decorations_->effects() : std::span<const render::SimWorldEffect>();
            world = composer_.effects(world);
            render::particles::sync_sim_frame(*pattach_, composer_.frame, tbl, *models_, *builder_, pose_fn_ ? &pose_fn_ : nullptr, &popt_,
                                              world);
            sync_weather_emitter();  // before the update that spawns its particles
            const uint32_t p_steps = effect_cursor_.consumed_cursor() > 0 ? effect_cursor_.take_particle_steps() : pending_ticks_;
            pworld_->update(render::particles::ParticleWorld::tick_delta(p_steps));
            pending_ticks_ = 0;
            stats_.particles_spawned = pworld_->stats().spawned;
        }
#endif
    }
    // Selection circles (P2): the blob's own material. Space: a flat blob instance at the unit. Land (#315): a terrain
    // shadow blob draped over the grid (retail's alTerrainShadowBlob), drawn after the object blob shadows of the same
    // material table (WorldRenderer decorations: the material's BlobStencilMasked passes).
    if (scene_) {
        const auto passes = composer_.blobs(start_info_.space, p.curr ? &composer_.frame : nullptr, start_info_.local_player, overlays_->preview,
                                            overlays_->rings, overlays_->heal_selection);
        std::function<float(float, float)> ground;
        if (passes.ground) {
            const auto* map = &scene_->map();
            ground = [map](float x, float y) { return map->terrain.sample_height(x, y); };
            scene_blobs_.assign(composer_.shadow_blobs.begin(), composer_.shadow_blobs.end());
            for (const auto& b : overlays_->blobs) {
                const uint32_t idx = selection_material(b.material);
                if (idx < blob_mats_.size()) scene_blobs_.push_back(ui::selection_ground_blob(b, idx));
            }
            scene_->set_shadow_blobs(scene_blobs_);
        } else {
            for (const auto& b : overlays_->blobs) {
                render::GpuModel* m = selection_model(gpu, b.material);
                if (!m) continue;
                gpu.renderer.make_resident(*m);
                main.push_back(ui::selection_blob_instance(*m, b));
            }
        }
        const render::TextureSource texture = [&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); };
        if (passes.jammers) jam_models_.build(gpu.renderer, texture, composer_.frame, ground, main);
        auto upload = [&](std::span<const render::JamBlob> blobs) {
            if (!blobs.empty()) jam_models_.build_blobs(gpu.renderer, texture, blobs, ground, main);
        };
        upload(passes.preview);
        upload(passes.rings);
        upload(passes.heal);
    }
    // vis1 t01 (WEATHER_VISUALS §2): the lightning-flash schedule at wall-clock steps (render frames, paused or not).
    {
        const auto now = std::chrono::steady_clock::now();
        const double dt = have_last_prepare_ ? std::chrono::duration<double>(now - last_prepare_).count() : 0.0;
        last_prepare_ = now;
        have_last_prepare_ = true;
        lightning_.advance(scene_ ? weather_.lightning : 0.0f, dt);
    }
    if (scene_) {
        apply_environment();  // before update(), which re-applies it on the GPU side
        scene_->update(gpu.renderer, *gpu.streamer);
        if (p.curr) scene_->set_sim_tick(p.curr->tick);
        sky.assign(scene_->sky().begin(), scene_->sky().end());
    }
    sky.insert(sky.end(), bg_.begin(), bg_.end());
}

// cu8g t03 (CU8G_T02_ENV_PICK_RE §5): the battle's environment changed (Set_New_Environment): lighting / fog / bloom /
// shadow colour and land clouds through MapScene (GPU side on its next update; the skydomes stay), the particle wind from
// the new environment (land; space stays zero).
// use_scene() hands the new lighting to the renderer each frame as well.
void BattleView::apply_environment() {
    if (!scene_ || env_wanted_ == scene_->environment_index()) return;
    if (!scene_->set_environment(env_wanted_)) return;
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (prender_.initialized()) prender_.set_wind(scene_->scene_wind());
#endif
}

// the uploaded model of a selection material by name (case-insensitive; unknown / empty: the fallback). Null when
// there is no material or its upload failed.
void BattleView::set_waypoint_lines(std::span<const ui::HudWaypointLine> lines) {
    waypoint_lines_.clear();
    waypoint_flags_.clear();
    const terrain::MapData* map = scene_ && !start_info_.space ? &scene_->map() : nullptr;
    for (const ui::HudWaypointLine& l : lines) {
        render::WaypointLine w;
        for (const ui::Vec3& p : l.points)
            w.points.push_back({p.x, p.y, map ? map->terrain.sample_height(p.x, p.y) + render::kWaypointLineLift : p.z});
        w.dash = l.dash_world;
        w.gap = l.gap_world;
        w.phase = l.phase_world;
        if (w.points.size() < 2) continue;
        render::waypoint_flag_transforms(w, map ? render::kWaypointLineLift : 0.0f, waypoint_flags_);  // #1247
        waypoint_lines_.push_back(std::move(w));
    }
}

uint32_t BattleView::selection_material(const std::string& material) const {
    if (!material.empty())
        for (size_t i = 0; i < blob_mats_.size(); ++i)
            if (ascii_iequals(blob_mats_[i].name, material)) return static_cast<uint32_t>(i);
    return blob_fallback_;
}

render::GpuModel* BattleView::selection_model(GpuCore& gpu, const std::string& material) {
    const uint32_t idx = selection_material(material);
    if (idx >= blob_mats_.size()) return nullptr;
    for (const std::unique_ptr<SelectionModel>& m : sel_models_)
        if (m->material == idx) return m->ok ? &m->model : nullptr;
    auto m = std::make_unique<SelectionModel>();
    m->material = idx;
    const render::TextureSource blob_tex = [&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); };
    std::string e2;
    m->ok = gpu.renderer.upload_model(ui::selection_blob_model(blob_mats_[idx]), blob_tex, m->model, nullptr, &e2);
    sel_models_.push_back(std::move(m));
    return sel_models_.back()->ok ? &sel_models_.back()->model : nullptr;
}

// vis1 t01 (WEATHER_VISUALS §1): the running scenario's emitter_name as one particle system at the origin (its emitters
// are weather particles: camera-relative cube, ANIM_PARTICLES B.4), its Emitter_Intensity as the system Detail scalar
// (active slots = intensity x pool; set without smoothing). A changed or stopped scenario removes the old system at once.
void BattleView::sync_weather_emitter() {
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (!pworld_ || !plib_) return;
    const std::string want = weather_.active ? weather_.emitter : std::string{};
    if (want != weather_fx_name_ || (weather_fx_ != 0 && !pworld_->valid(weather_fx_))) {  // changed, or the system ended
        if (weather_fx_ != 0 && pworld_->valid(weather_fx_)) {
            pworld_->set_visible(weather_fx_, false);
            pworld_->release(weather_fx_);
        }
        weather_fx_ = 0;
        weather_fx_name_ = want;
        if (!want.empty())
            if (render::particles::SystemPtr def = plib_->get(want)) weather_fx_ = pworld_->create(std::move(def), render::Mat3x4::identity());
    }
    if (weather_fx_ != 0 && pworld_->valid(weather_fx_)) {
        const float intensity = weather_.emitter_intensity;
        pworld_->set_scalar(weather_fx_, render::particles::SystemScalar::Detail, std::span<const float>(&intensity, 1), 0.0f);
    }
#endif
}

// R5 fog of war: the latest snapshot's copy of the local player's grid (an empty input disables the world's fog).
// Before FrameRing::begin_frame / Uploader::record_acquires: WorldRenderer::set_fog_of_war supersedes an upload still in
// flight by destroying its image, which must not happen after this frame's acquire barriers were recorded.
void BattleView::pre_frame(const BattleOverlayFrame& overlays) {
    overlays_ = &overlays;
    set_space_reinforcement_overlay(overlays.space_reinforcement);
    set_waypoint_lines(overlays.paths);
    if (!scene_) return;
    active_frame_ = exchange_.acquire();
    active_appearance_ = active_frame_.curr ? active_frame_.curr->appearance : nullptr;
    if (active_appearance_) {
        env_wanted_ = active_appearance_->environment_index;
        weather_ = active_appearance_->weather;
    }
    const render::SnapshotBuffer::Pair p = active_frame_.snapshots();
    if (!p.curr) return;
    const render::SnapshotTiming& timing = active_frame_.curr->timing;
    if (reinforce_overlay_.sync.matches(timing.generation, timing.mode_instance, p.curr->tick, active_frame_.published)) return;
    reinforce_overlay_.sync.set(timing.generation, timing.mode_instance, p.curr->tick, active_frame_.published);
    const bool fow_hidden = fow_render_hidden_ || (active_appearance_ && active_appearance_->fow_render_hidden);
    if (p.curr->fog && !fow_hidden) {
        const bool want_reinforce = start_info_.space && fog_.space_reinforce();
        reinforce_overlay_.mask.update(timing.generation, timing.mode_instance, active_frame_.curr->reinforce_overlay.get(),
                               want_reinforce);
        fog_.update(scene_->world(), reinforce_overlay_.mask.fog_input_for(*p.curr->fog, want_reinforce), start_info_.space);
    } else if (fog_.active()) {
        fog_.update(scene_->world(), render::FogFrameInput{}, start_info_.space);
    }
    if (blocking_models_ == Blocking::Always) scene_->world().finish_fow_upload();  // scripted runs: this snapshot's fog draws this frame
    stats_.fog_drawn = fog_.active();
}

// --- R3/R5 render ---
void BattleView::set_space_reinforcement_overlay(bool on) {
    if (fog_.space_reinforce() == on) return;
    fog_.set_space_reinforce(on);
    reinforce_overlay_.sync.reset();  // re-convert (palette 3 / cached mask) at the next pre_frame without waiting for a tick
}
// --- end R3/R5 render ---

float BattleView::type_radius(objects::TypeIndex t) {
    if (!models_ || !table_ || t >= table_->size()) return 0.0f;
    const render::GpuModel* m = models_->type_model(t);
    if (!m) return 0.0f;
    return m->drawn_sphere().radius * (*table_)[t].scale;
}

ui::Vec3 BattleView::type_half_extents(objects::TypeIndex t, bool scaled) {
    if (!models_ || !table_ || t >= table_->size()) return {};
    const render::GpuModel* m = models_->type_model(t);
    if (!m) return {};
    const assets::Aabb b = m->drawn_bounds();
    if (!b.valid()) return {};
    const float s = 0.5f * (scaled ? (*table_)[t].scale : 1.0f);
    return {(b.max.x - b.min.x) * s, (b.max.y - b.min.y) * s, (b.max.z - b.min.z) * s};
}

bool BattleView::world_box(const render::SnapshotObject& o, ui::Vec3& center, ui::Vec3 (&axes)[3]) {
    if (!models_ || !table_ || o.type >= table_->size()) return false;
    const render::GpuModel* m = models_->type_model(o.type);
    if (!m) return false;
    const assets::Aabb b = m->drawn_bounds();
    if (!b.valid()) return false;
    const assets::Mat3x4 xf = render::object_transform(o, (*table_)[o.type].scale);
    const assets::Float3 c = xf.transform_point({0.5f * (b.min.x + b.max.x), 0.5f * (b.min.y + b.max.y), 0.5f * (b.min.z + b.max.z)});
    center = {c.x, c.y, c.z};
    const assets::Float3 h{0.5f * (b.max.x - b.min.x), 0.5f * (b.max.y - b.min.y), 0.5f * (b.max.z - b.min.z)};
    const assets::Float3 ax[3] = {xf.transform_dir({h.x, 0, 0}), xf.transform_dir({0, h.y, 0}), xf.transform_dir({0, 0, h.z})};
    for (int i = 0; i < 3; ++i) axes[i] = {ax[i].x, ax[i].y, ax[i].z};
    return true;
}

bool BattleView::bone_world(const render::SnapshotObject& o, std::string_view name, assets::Mat3x4& out) {
    if (!models_ || !table_ || o.type >= table_->size() || name.empty()) return false;
    const render::GpuModel* m = models_->type_model(o.type);
    if (!m || !m->asset) return false;
    const int32_t bone = m->asset->skeleton.find(name);
    if (bone < 0) return false;
    std::span<const assets::Mat3x4> pose;
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
    auto app = active_appearance_;
    if (!app) {
        const auto latest = exchange_.acquire();
        app = latest.curr ? latest.curr->appearance : nullptr;
    }
    if (app && app->anim_poses)
        pose = static_cast<const render::AnimPoseCache*>(app->anim_poses.get())->pose(o.id, m->asset->skeleton.size());
#endif
    out = render::attachment_transform(*m->asset, render::object_transform(o, (*table_)[o.type].scale), pose, bone);
    return true;
}

void BattleView::bombard_tick(std::span<const sim::BattleRecords::BombardFlashEvent> shots) {
    const ui::Vec3 look = camera_.look_at();
    bombard_.step(look.x, look.y);
    for (const sim::BattleRecords::BombardFlashEvent& e : shots)
        bombard_.add({e.at.x, e.at.y, e.at.z}, {e.color.x, e.color.y, e.color.z}, e.intensity,
                     static_cast<int32_t>(static_cast<float>(galactic::econ::kFramesPerSecond) * e.seconds));  // FPS x seconds (0x140b0a340) [M]
}

void BattleView::use_scene(GpuCore& gpu) {
    if (!scene_) return;
    render::Lighting lit = scene_->lighting();
    render::apply_fog_plane_alpha(lit, weather_.active ? weather_.fog_alpha : 0.0f);  // vis1 t01 (WEATHER_VISUALS §3)
    lit.flash = lightning_.light();                                                  // vis1 t01 (§2)
    lit.bombard = bombard_.lights();                                                 // #314
    const bool pub_fog_ok = !active_appearance_ || (active_appearance_->fog_master && active_appearance_->fog_distance);
    lit.fog_enabled = lit.fog_enabled && fog_master_ && fog_distance_ && pub_fog_ok;  // Enable_Fog / Enable_Distance_Fog
    gpu.renderer.set_lighting(lit);
    gpu.renderer.set_world(&scene_->world());
#ifdef ALAMO_PARTICLES_HAVE_SIM
    gpu.renderer.set_scene_hook(prender_.initialized() ? &prender_ : nullptr);
#endif
}

ui::CameraParams BattleView::camera_params(uint32_t w, uint32_t h) const {
    return camera_.params(static_cast<float>(w) / static_cast<float>(std::max(1u, h)));
}

float BattleView::clear_color(int i) const {
    if (!scene_) return i == 3 ? 1.0f : 0.0f;
    const render::Float3 c = scene_->clear_color();
    return i == 0 ? c.x : i == 1 ? c.y : i == 2 ? c.z : 1.0f;
}

float BattleView::load_progress() const {
    if (!scene_) return 0.0f;
    float f = scene_->ready() ? 0.5f : 0.1f;
    if (models_ && models_->requested() > 0)
        f += 0.5f * static_cast<float>(models_->ready() + models_->failed()) / static_cast<float>(models_->requested());
    else if (scene_->ready())
        f += 0.5f;
    return std::min(f, 1.0f);
}

bool BattleView::settled(const render::DrawStats& ds) const {
    if (!scene_) return false;
    const auto& ws = scene_->world().stats();
    bool fx = true;
#ifdef ALAMO_PARTICLES_HAVE_SIM
    fx = !prender_.initialized() || prender_.last_stats().textures_pending == 0;
#endif
    return scene_->ready() && ws.terrain_pending == 0 && ws.water_pending == 0 && ws.decorations.pending == 0 && (!models_ || models_->all_finished()) &&
           fx && ds.pending_pipeline == 0 && ds.translation_pending == 0 && ds.post_pending == 0;
}

ProfileSceneStats BattleView::profile_stats() const {
    ProfileSceneStats s;
    s.units = static_cast<uint32_t>(composer_.frame.objects.size());
    if (scene_) {
        const auto& ws = scene_->world().stats();
        s.pending_assets += ws.terrain_pending + ws.water_pending + ws.decorations.pending;
        if (!scene_->ready()) s.pending_assets += 1u;
    }
    if (models_) {
        const uint32_t done = models_->ready() + models_->failed();
        if (models_->requested() > done) s.pending_assets += models_->requested() - done;
    }
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (pworld_) s.particles = pworld_->stats().live_particles;
    if (prender_.initialized()) s.pending_assets += prender_.last_stats().textures_pending;
#endif
    return s;
}

}  // namespace alamo::game
