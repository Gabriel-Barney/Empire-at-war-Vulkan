#include "game_render.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "alamo/core/ascii.hpp"
#include "alamo/galactic/economy.hpp"  // #314 kFramesPerSecond
#include "alamo/core/host_fs.hpp"
#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/game/mod_check.hpp"  // prebuild_mod_effects
#include "alamo/render/galactic/galactic_view_options.hpp"
#include "alamo/render/pipelines.hpp"
#include "alamo/render/snapshot_fill.hpp"  // #812 the one snapshot fill
#include "alamo/sim/battle_read_view.hpp"  // #812 the fill reads the battle through the view
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"  // #1294 spent_flame
#include "alamo/ui/render_bridge.hpp"
#ifdef ALAMO_SIM_HAVE_ANIM
#include "alamo/sim/sim_anim.hpp"
#endif
// --- OI render: Lua Attach_Particle_Effect requests (story VMs) ---
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/presentation.hpp"
#include "alamo/sim/story_session.hpp"
#endif
// --- end OI render ---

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
        cd.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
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
    js = &j;
    rhi::FrameRingDesc fd;
    fd.frames_in_flight = 2;
    fd.uniform_bytes = 128ull << 20;
    fd.recording_threads = render::ring_recording_threads(1, j.thread_count());
    if (!alloc.init(c) || !up.init(c, alloc) || !ring.init(c, alloc, fd)) {
        if (err) *err = "rhi init failed";
        return false;
    }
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
    rd.js = &j;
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
    ui::HudRendererDesc hd;
    hd.color_format = kColorFormat;
    hd.depth_format = kDepthFormat;
    if (!hud.init(c, alloc, up, hd)) {
        if (err) *err = "HUD renderer init failed";
        return false;
    }
    cache = std::make_unique<assets::AssetCache>(*d.files, effects->model_load_options());
    streamer = std::make_unique<render::ModelStreamer>(renderer, *cache, j);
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
    ropt.threads = gpu.js->worker_count();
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
    render::particles::ParticleTextureSource tex = [&gpu](std::string_view n) { return gpu.cache->texture(n, assets::TextureRole::Color); };
    if (prender_.init(*gpu.ctx, gpu.alloc, gpu.up, *pworld_, std::move(tex))) {
        prender_.set_sort_range(render::MapScene::kFar);
        pattach_ = std::make_unique<render::particles::ProxyAttachments>(*pworld_, *plib_);
    } else {
        std::fprintf(stderr, "galactic: particle renderer init failed - no corruption smoke\n");
    }
#endif
}

void GalacticView::set_simplified_colors(const galactic::GalacticSim& sim, const render::SimplifiedColors& c) {
    const bool changed = c.on != simplified_.on;
    simplified_ = c;
    if (!changed || !builder_) return;
    palette_ = render::make_galactic_palette(sim, colors_, local_, simplified_);
    builder_->options().simplified_colors = simplified_.on;
    builder_->options().friendly = render::route_friendly_players(sim, local_);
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
    // [port] start on the local player's first planet (row order), else the galaxy centre.
    Vec3 look{0.5f * (x0 + x1), 0.5f * (y0 + y1), 0};
    for (const galactic::PlanetState& p : sim.planets())
        if (p.is_planet && p.owner == local_player) {
            look = {p.position.x, p.position.y, 0};
            break;
        }
    camera_.set_look_at({look.x, look.y, 0});
    buffer_.clear();
    pulses_.clear();  // #331 another galaxy: no light effect carries over
    route_owners_.clear();  // #1067 nothing remembered in another galaxy (0x3fd930 resets +0x9c to -1)
}

void GalacticView::capture(const sim::SimHost& host) {
    auto snap = std::make_shared<render::GalacticSnapshot>();
    if (!render::capture_galactic_snapshot(host, types_, palette_, *snap, jobs::make_parallel_for(*gpu_->js))) return;
    // Fog globes: planets the local player has not revealed (PlayerView) draw fogged.
    if (const galactic::GalacticSim* g = render::find_galactic_sim(host)) {
        render::apply_galactic_fog(*g, local_, *snap);
        render::apply_galactic_route_owners(*g, local_, *snap, route_owners_);  // #1067 lanes show only seen owners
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
        // #331 an ability particle object's lifetime ran out: its system stops spawning, its particles finish.
        std::erase_if(timed_fx_, [&](const TimedParticle& t) {
            if (!pworld_->valid(t.handle)) return true;
            if (now_s < 0.0 || now_s < t.release_s) return false;
            pworld_->release(t.handle);
            return true;
        });
        const double dt = now_s >= 0.0 && last_frame_s_ >= 0.0 ? std::clamp(now_s - last_frame_s_, 0.0, 0.1) : 1.0 / 30.0;
        if (now_s >= 0.0) last_frame_s_ = now_s;
        pworld_->update(static_cast<float>(dt));
    }
#endif
}

bool GalacticView::spawn_planet_particle(std::string_view type, uint32_t planet, std::span<const std::string> bones,
                                         int32_t lifetime_frames, double now, bool lua) {
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (!pworld_ || !plib_ || !builder_ || !models_ || type.empty() || planet == 0) return false;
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
    if (lua && bones.empty() && types_[t].scale > 0.0f && types_[t].scale != 1.0f) {
        // The Lua planet markers draw Scale_Factor times their file size (retail TR capture: p_influence_N, Scale_Factor
        // 1.5, as tall as the planet). [port] the port's particles take no size from the attach transform, so the
        // marker's system is a copy with its size track scaled (one copy per model and scale).
        const std::string key = types_[t].model + "|" + std::to_string(types_[t].scale);
        render::particles::SystemPtr& scaled = lua_scaled_defs_[key];
        if (!scaled) {
            auto copy = std::make_shared<render::particles::SystemDef>(*def);
            for (render::particles::EmitterDef& e : copy->emitters) {
                for (float& v : e.tracks[render::particles::kScale].v) v *= types_[t].scale;
                e.reach *= types_[t].scale;
            }
            scaled = std::move(copy);
        }
        def = scaled;
    }
    const render::Mat3x4 m = lua && bones.empty() ? render::GalacticSceneBuilder::planet_lua_effect_transform(*p)
                                                  : builder_->planet_attach_transform(*p, *models_, bones, types_[t].scale);
    const render::particles::ParticleWorld::Handle h = pworld_->create(std::move(def), m);
    if (h == 0) return false;
    const int32_t frames = lifetime_frames > 0 ? lifetime_frames : 30;
    timed_fx_.push_back({h, (now >= 0.0 ? now : 0.0) + static_cast<double>(frames) / galactic::econ::kFramesPerSecond});
    return true;
#else
    (void)type, (void)planet, (void)bones, (void)lifetime_frames, (void)now, (void)lua;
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
    gpu.renderer.set_scene_hook(prender_.initialized() ? &prender_ : nullptr);  // corruption smoke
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
#ifdef ALAMO_PARTICLES_HAVE_SIM
    lua_scaled_defs_.clear();
#endif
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

// ------------------------------------------------------------------------------------------------ battle
bool BattleView::start(GpuCore& gpu, const GameData& data, const GameSession& session, uint32_t width, uint32_t height, std::string* err) {
    gpu_ = &gpu;
    types_ = &data.types;
    // ledger: consumes GameConstants.Mouse_Over_Highlight_Scale
    hover_scale_ = data.db.constants().get_float("Mouse_Over_Highlight_Scale", 1.5f);
    // #1343 GUI_Cycle_Color (FoC 1, -1, -1): the Find_Weakness mark's colour cycle (0x6fb360 -> 0x392ba0(pick, 4)),
    // at GUI_Cycle_Speed / GUI_Darken_Level as the galactic cycles.
    if (const auto v = data.db.constants().get("GUI_Cycle_Color"))  // ledger: consumes GameConstants.GUI_Cycle_Color
        if (const auto c = data::parse_vec3(*v)) {
            weak_color_[0] = c->x;
            weak_color_[1] = c->y;
            weak_color_[2] = c->z;
        }
    weak_speed_ = data.db.constants().get_float("GUI_Cycle_Speed", weak_speed_);
    weak_darken_ = data.db.constants().get_float("GUI_Darken_Level", weak_darken_);
    // #1247 (0x3e240 [H]): the model placed at each waypoint.
    // ledger: consumes GameConstants.WaypointFlagModelName
    waypoint_flag_model_.clear();
    if (const auto v = data.db.constants().get("WaypointFlagModelName")) waypoint_flag_model_ = std::string(*v);
    pulses_.clear();  // shield hit flash (T14 "GameConstants.Shield_Flash_Duration family")
    shield_flash_duration_ = data.db.constants().get_float("Shield_Flash_Duration", 0.1f);  // ledger: consumes GameConstants.Shield_Flash_Duration
    gui_flash_level_ = data.db.constants().get_float("GUI_Flash_Level", 3.0f);  // ledger: consumes GameConstants.GUI_Flash_Level
    // ledger: consumes GameConstants.GUI_Rapid_Flash_Duration
    gui_rapid_flash_duration_ = data.db.constants().get_float("GUI_Rapid_Flash_Duration", 0.1f);
    if (const auto v = data.db.constants().get("Shield_Flash_Scale")) {  // ledger: consumes GameConstants.Shield_Flash_Scale
        float c[3];
        if (data::parse_floats(*v, c, 3) == 3) std::copy(c, c + 3, shield_flash_color_);
    }
    lob_chargeups_.clear();
    ability_fx_.reset();  // vis1 t06
    local_ = session.local_player();
    const sim::TacticalBattle* b = session.battle();
    const sim::TacticalMode* tm = session.host().modes().top_tactical();
    if (!b || !tm) {
        if (err) *err = "no battle running";
        return false;
    }
    space_ = tm->kind() == objects::ModeKind::Space;
    {  // #733 Land_Terrain_Model_Mapping: the map's environment (TerrainType, map info count 4: Temperate .. Urban)
        static constexpr const char* kEnv[] = {"Temperate", "Arctic", "Desert", "Forest", "Swamp", "Volcanic", "Urban"};
        const uint32_t e = b->map().info.counts[4];
        const std::string_view env = !space_ && e < std::size(kEnv) ? std::string_view(kEnv[e]) : std::string_view();
        table_.build(data.types, space_ ? objects::ModeKind::Space : objects::ModeKind::Land, gpu.resolver.get(), env);
    }
    table_.set_owner_colours(session.spec().kind == SessionKind::Skirmish ? session.spec().skirmish.colors : std::vector<uint8_t>{});  // p4uia t02
    if (const galactic::GalacticSim* g = session.galaxy()) {  // player id -> faction, for the neutral-owner colour
        std::vector<uint32_t> factions;
        for (const auto& p : g->players()) factions.push_back(p.faction);
        table_.set_owner_factions(std::move(factions));
    }
    builder_ = std::make_unique<render::SimInstanceBuilder>(table_, gpu.resolver.get());
    // #732 Faction.Bribed_Color (0x3a0c20 [H]): per player its faction's colour (0..255 -> 0..1, as Stealth_Color [M]);
    // FoC Underworld 155, 153, 119, 255. A player whose faction has none: no entry beyond white.
    if (const galactic::GalacticSim* g = session.galaxy()) {
        std::vector<materials::float4> bribed(g->players().size(), materials::float4{1, 1, 1, 1});
        for (size_t p = 0; p < g->players().size(); ++p) {
            const uint32_t f = g->players()[p].faction;
            if (f >= g->rules().factions.size()) continue;
            float c[4] = {255, 255, 255, 255};
            const size_t n = data::parse_floats(g->rules().factions[f].xml_text("Bribed_Color"), c, 4);
            if (n >= 3) bribed[p] = {c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, (n == 4 ? c[3] : 255.0f) / 255.0f};
        }
        builder_->set_bribed_colors(std::move(bribed));
    }
    {  // #734 GameConstants Nebula_Effect_Color (0x3a0c20 space branch [H]; 0x16 RGBA / 255, FoC 255,255,255,64)
        // ledger: consumes GameConstants.Nebula_Effect_Color
        float c[4] = {255, 255, 255, 64};
        const data::XmlNode& root = game_constants(data);
        if (root) (void)data::parse_floats(root.child_text("Nebula_Effect_Color"), c, 4);
        builder_->set_nebula_color({c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, c[3] / 255.0f});
    }
    const std::string map = session.spec().kind == SessionKind::Skirmish ? session.spec().skirmish_map : b->request().map;
    scene_ = std::make_unique<render::MapScene>();
    scene_->set_objects_enabled(false);  // the battle's objects replace the placements
    scene_->set_runtime_decals_enabled(!space_);
    std::string e;
    bool ok = scene_->load(*data.files, map, gpu.resolver.get(), jobs::make_parallel_for(*gpu.js), &e);
    // #1344: the battle's map load repainted its terrain copy (TERRAIN_TEXTURE_MODIFICATION, 0x1341e0); the scene takes
    // those bytes before start() uploads the terrain, so the patches show the repaint from the first frame.
    if (ok && !space_ && !scene_->apply_terrain_material(b->map().terrain.material, jobs::make_parallel_for(*gpu.js), &e) &&
        !e.empty())
        ok = false;
    // cu8g t02 (CU8G_T02_ENV_PICK_RE §1 / §2): the battle's environment (the map-load pick; a loaded save: the map's start
    // index) before start(), which applies its lighting, clouds and skydomes.
    env_wanted_ = b->environment_index();
    if (ok) scene_->set_environment(env_wanted_);
    if (!ok || !scene_->start(gpu.renderer, *gpu.streamer, *gpu.cache, {}, &e)) {
        if (err) *err = "battle map " + map + ": " + e;
        scene_.reset();
        return false;
    }
    ropt = render::RecordOptions{};
    ropt.threads = gpu.js->worker_count();
    scene_->apply(ropt);
    // weather presentation state and the blob shadows' material table (the scene's ShadowBlobMaterials).
    weather_ = {};
    bombard_.clear();  // #314 no bombardment light outlives its battle
    lightning_ = render::LightningFlash{};
    have_last_prepare_ = false;
    weather_fx_ = 0;
    weather_fx_name_.clear();
    blob_shadows_.set_materials(scene_->blob_materials());
    shadow_blobs_.clear();
    models_ = std::make_unique<render::StreamedSimModels>(table_, *gpu.streamer);
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
    pose_fn_ = [this](objects::ObjectId id, const render::GpuModel& m) {
        if (!m.asset) return std::span<const render::Mat3x4>{};
        return poses_.pose(id, m.asset->skeleton.size());
    };
    builder_->set_pose_source(pose_fn_);
    builder_->set_visibility_source([this](objects::ObjectId id, const render::GpuModel& m) {
        if (!m.asset) return std::span<const uint8_t>{};
        return poses_.visibility(id, m.asset->skeleton.size());
    });
#endif
    // mcx6 t04 (binding-consumer: Hide_Sub_Object): the sub-meshes Lua hid on an object (the app's session outlives the view).
    builder_->set_hidden_mesh_source([s = &session](objects::ObjectId id) { return s->hidden_sub_objects(id); });
    // #1294 (0x7061b0 [H]): a Personal_Flame_Thrower whose flaming stopped hides its Flame_Emitter_Model_Name proxy.
    builder_->set_hidden_proxy_source([s = &session](objects::ObjectId id) -> std::string_view {
        const sim::TacticalBattle* b = s->battle();
        if (!b) return {};
        const sim::LiveBattleReadView rv(*b);
        const tactical::abilities::AbilitySystem* ab = rv.ability_system();
        // the world's clip: FLAME_ATTACK (0x2d) still playing after the flaming stopped
        const tactical::abilities::SpecialAbilityDesc* d = ab && b->world_clip_type(id) == 0x2d ? ab->spent_flame(id) : nullptr;
        // ledger: consumes Personal_Flame_Thrower_Ability.Flame_Emitter_Model_Name
        return d ? std::string_view(d->flame_emitter_model_name) : std::string_view{};
    });
    // mcx6 t05 (binding-consumer: GameObjectWrapper.Show_Emitter): the particle groups the story script showed / hid.
    emitter_groups_.clear();
    builder_->set_emitter_source([this](objects::ObjectId id) {
        const auto it = emitter_groups_.find(id);
        if (it == emitter_groups_.end()) return render::SimInstanceBuilder::EmitterOverride{};
        return render::SimInstanceBuilder::EmitterOverride{it->second.show, it->second.hide};
    });
#ifdef ALAMO_PARTICLES_HAVE_SIM
    pworld_ = std::make_unique<render::particles::ParticleWorld>(1u << 21);
    if (gpu.js) pworld_->set_parallel(jobs::make_parallel_for(*gpu.js));  // the systems' steps across the pool
    plib_ = std::make_unique<render::particles::ParticleLibrary>(data.files.get());
    render::particles::ParticleTextureSource tex = [&gpu](std::string_view n) { return gpu.cache->texture(n, assets::TextureRole::Color); };
    if (!prender_.init(*gpu.ctx, gpu.alloc, gpu.up, *pworld_, std::move(tex))) {
        if (err) *err = "particle renderer init failed";
        return false;
    }
    prender_.set_sort_range(render::MapScene::kFar);
    // cu8f t05 (CU8F_T03_T05_RE §2.2): the scene wind at map load (land: the active environment's, space: zero); cu8g t03:
    // rewritten by apply_environment after Set_New_Environment.
    prender_.set_wind(scene_->scene_wind());
    // the land terrain's height grid for the particles' ground behaviour (space: none).
    if (!space_) {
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
    decorations_ = std::make_unique<render::SimDecorations>(surface_fx_, table_, space_ ? nullptr : &scene_->map().terrain);
    decorations_->set_bone_source(render::model_bone_source(table_, *models_, pose_fn_ ? &pose_fn_ : nullptr));
    // --- end R3/R5 render ---
    // --- R5 render: ability beams (ABILITY_VISUALS 2 / 4): GameConstants fallbacks, LightningEffectTypes, per-special styles ---
    {
        render::BeamConstants beam_gc;
        render::parse_beam_constants(game_constants(data), beam_gc);
        beam_styles_.build(data.types, beam_gc);
        render::LightningLibrary lightning = render::LightningLibrary::builtin();
        std::vector<uint8_t> xml;
        if (data.files->read("Data\\XML\\LightningEffectTypes.xml", xml)) lightning.load(xml);
        const render::TextureSource beam_tex = [&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); };
        beams_on_ = gpu.renderer.init_beams(beam_tex, &lightning);
        beam_bone_ = render::model_bone_source(table_, *models_, pose_fn_ ? &pose_fn_ : nullptr);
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
        const std::string_view cam_name = ui::tactical_camera_name(space_, uc);
        const ui::TacticalCameraConstants* c = ui::find_camera(cams, cam_name);
        camera_ = ui::TacticalCameraController(c                        ? *c
                                               : cam_name == "Unlocked" ? ui::unlocked_defaults()
                                               : space_                 ? ui::space_mode_defaults()
                                                                        : ui::land_mode_defaults(),
                                               uc.tactical);
        camera_.set_land_mode(!space_);  // #297: the view-dependent look-at bound and the terrain clearance
        const tactical::Aabb& bb = tm->bounds();
        if (bb.max.x - bb.min.x < 1.0e5f) camera_.set_bounds({bb.min.x, bb.min.y, bb.max.x, bb.max.y});
        if (!space_) {  // land: the look-at follows the terrain (P1)
            const terrain::MapData* m = &scene_->map();
            camera_.set_terrain_height([m](float x, float y) { return m->terrain.sample_height(x, y); });
        }
        // #47 t11 (legacy docs/re/P1_CAMERA_INPUT.md 4.4, map loaders 0x3b8cd0 / 0x4d80b0 [H]): the map's 0x103 camera
        // look-at (mini 03; the origin without one), clamped, is the Home key's look-at.
        float home[3] = {0.0f, 0.0f, 0.0f};
        (void)terrain::raw_f32x3(scene_->map().playable.raw, 0x03, home);
        camera_.set_home({home[0], home[1], home[2]});
        const Vec3 look = b->start_look_at(*tm, local_);
        camera_.set_look_at({look.x, look.y, look.z});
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
    buffer_.clear();
    captured_any_ = false;
    pending_ticks_ = 0;
    stats_ = {};
    return true;
}

bool BattleView::spawn_move_ack(std::string_view type, ui::Vec3 p, float scale, bool normal) {
#ifdef ALAMO_PARTICLES_HAVE_SIM
    if (!pworld_ || !plib_ || type.empty()) return false;
    std::string model(type);  // a particle file name when no type of that name exists
    for (size_t t = 0; t < table_.size(); ++t)
        if (ascii_iequals(table_[static_cast<objects::TypeIndex>(t)].name, type)) {
            model = table_[static_cast<objects::TypeIndex>(t)].model;
            break;
        }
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

void BattleView::start_light_pulse(uint32_t id, render::LightPulse p, double now) {
    (void)render::start_light_pulse(pulses_, id, p, now);
}

void BattleView::rapid_flash(uint32_t id, double now) {
    if (id == 0 || !(gui_rapid_flash_duration_ > 0.0f)) return;
    render::LightPulse p;
    p.type = 1;
    p.c1[0] = p.c1[1] = p.c1[2] = 1.0f + gui_flash_level_;
    p.duration = gui_rapid_flash_duration_;
    p.repeats = 3;
    p.start = now;
    pulses_[id] = p;
}

void BattleView::stop(GpuCore& gpu) {
    acks_.clear();
    lob_chargeups_.clear();
    ability_fx_.reset();  // vis1 t06
    weather_ = {};
    bombard_.clear();  // #314 no bombardment light outlives its battle
    weather_fx_ = 0;  // the particle world goes below
    weather_fx_name_.clear();
    shadow_blobs_.clear();
    gpu.ring.wait_idle();
    gpu.ctx->wait_idle();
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
    beam_styles_ = render::BeamStyleTable{};
    for (const std::unique_ptr<SelectionModel>& m : sel_models_)
        if (m->ok) gpu.renderer.destroy_model(m->model);
    sel_models_.clear();
    blobs_.clear();
    if (scene_) scene_->stop(gpu.renderer);
    gpu.renderer.set_world(nullptr);
    scene_.reset();
    models_.reset();
    builder_.reset();
    buffer_.clear();
    frame_ = render::InterpolatedFrame{};
    main.clear();
    sky.clear();
    bg_.clear();
}

// SnapshotEffect::percent of a lobbing charge-up particle [port: one free key next to kEffectJamming].
constexpr uint8_t kEffectLobChargeup = 239;

std::vector<render::SnapshotEffect> BattleView::lob_chargeup_effects(const sim::TacticalBattle& battle) {
    // The order is gone (cancelled, unit dead) or charged: no particle.
    const sim::LiveBattleReadView rv(battle);  // #811
    std::erase_if(lob_chargeups_, [&rv](const TswCue& c) { return rv.fire_at_position_state(c.object) != 1; });
    std::vector<render::SnapshotEffect> fx;
    if (lob_chargeups_.empty() || types_ == nullptr) return fx;
    for (const TswCue& c : lob_chargeups_) {
        if (c.type == objects::kNone || c.type >= types_->size()) continue;
        const std::string_view particle = types_->get_string(c.type, "Lobbing_Superweapon_Chargeup_Particle");
        if (particle.empty()) continue;
        render::SnapshotEffect e;
        e.id = c.object;
        e.asset = std::string(particle);
        const objects::TypeIndex ti = table_.find(e.asset);  // a particle object type: its model, else the name as a file
        if (ti != objects::kNone && table_.valid(ti) && !table_[ti].model.empty()) e.asset = table_[ti].model;
        e.percent = kEffectLobChargeup;
        e.frame = c.frame;
        e.bone = std::string(types_->get_string(c.type, "Lobbing_Superweapon_Chargeup_Particle_Bone_Name"));
        fx.push_back(std::move(e));
    }
    return fx;
}

void BattleView::capture(const GameSession& session) {
    const sim::SimHost& host = session.host();
    auto snap = std::make_shared<render::SimSnapshot>();
    const ParallelFor pf = jobs::make_parallel_for(*gpu_->js);
    if (const sim::TacticalBattle* b = session.battle()) {  // every tick's cues, also when no snapshot is made
        if (const sim::TacticalMode* tm = host.modes().top_tactical())
            track_lob_chargeups(lob_chargeups_, tsw_cues(b->records().special_weapon_events(), tm->primary()));
        // the environment the script switched to (applied by prepare): the bindings change the battle's
        // index through ScriptHooks (CU8F_T03_T05_RE §2.2, CU8G_T02_ENV_PICK_RE §5).
        // binding-consumer: Set_New_Environment
        // binding-consumer: Set_Cinematic_Environment
        env_wanted_ = b->environment_index();
        // vis1 t01 (WEATHER_VISUALS §1-§3): the land weather's presentation values. Without a running scenario the lightning
        // is the active environment's own (TEE 21); the emitter is the scenario of the active environment's Weather effect.
        render::WeatherView w;
        if (!space_) {
            const terrain::Environment* env = render::active_environment(b->map(), b->environment_index());
            if (env) w.lightning = env->lightning_intensity;
            if (const sim::LiveBattleReadView rv(*b); rv.weather_active()) {  // #811
                w.active = true;
                w.emitter_intensity = rv.weather_intensity();
                w.lightning = rv.weather_lightning();
                w.fog_alpha = rv.weather_fog_alpha();
                if (env && b->weather_data())
                    if (const tactical::combat::WeatherScenario* sc = b->weather_data()->find(env->weather_effect)) w.emitter = sc->emitter;
            }
        }
        weather_ = std::move(w);
    }
    // #812: the fill's inputs from the host (plain data, only while there is a tactical mode to capture), then the one
    // fill with the order inside it (render/snapshot_fill.hpp).
    const sim::TacticalBattle* b = session.battle();
    const bool tactical = host.modes().top_tactical() != nullptr;
    std::optional<sim::LiveBattleReadView> view;
    if (b) view.emplace(*b);
    render::SnapshotFill in;
    in.table = &table_;
    in.beam_styles = &beam_styles_;
    in.prev = buffer_.latest().curr.get();  // R5: laser-defense zaps (the tick clears the sim event), ability events
    in.local_player = local_;
    // R5: the local player's FOW grid + HideWhenFogged marks. Not in the attract demo (GameSession::view_draws_fog): the
    // original's cinematic camera clears the FOW render option at every shot start, so the demo never draws fog, with or
    // without a DEMO_CONTROLLER reveal (legacy docs/re/MAIN_MENU_BACKGROUND.md §4a). Presentation only: the demo's sim fog is unchanged.
    in.draw_fog = session.view_draws_fog();
    // OI render: space reinforcement overlay cells (TACTICAL_GAPS §5.5) while the overlay is shown.
    in.fog_reinforce = space_ && fog_.space_reinforce();
    // q6 t19 (OBJECT_SCRIPTS §10.3): Lua Hide(true) - no model, particles, ghost or surface FX (presentation only).
    in.script_hidden = [&session](objects::ObjectId id) { return session.script_hidden(id); };
    std::vector<render::SnapshotEffect> lob_fx, lua_fx;
    if (b && tactical) lob_fx = lob_chargeup_effects(*b);  // lobbing charge-up particles
    in.host_effects = lob_fx;
#ifdef ALAMO_SIM_HAVE_STORY
    // --- OI render: Lua Attach_Particle_Effect requests of the story VMs (lua::PresentationLog::particle_effects, made since
    // this battle's first frame [port: the request frame is the VM's sim frame]) as attached effects ---
    // binding-consumer: GameObjectWrapper.Attach_Particle_Effect (engine/lua/tools/gen_bindings.py effect ledger)
    if (b)
        if (const sim::StorySession* story = host.story())
            if (const sim::TacticalMode* tm = host.modes().top_tactical())
                // presentation() is a non-const getter; the log is only read here (between ticks).
                if (const lua::PresentationLog* log = const_cast<sim::StorySession*>(story)->presentation()) {
                    emitter_groups_ = game::emitter_overrides(log->state().emitters);  // Show_Emitter
                    const uint64_t since = host.frame() >= tm->frame() ? host.frame() - tm->frame() : 0;
                    lua_fx = render::snapshot_lua_effects(log->particle_effects(), table_, since);
                }
    // --- end OI render ---
#endif
    in.lua_effects = lua_fx;
    std::vector<render::SnapshotCorpse> corpses;
    std::vector<render::SnapshotMuzzle> muzzles;
    std::vector<render::SnapshotFootPlant> foot_plants;
    bool animated = false;
#ifdef ALAMO_SIM_HAVE_ANIM
    // R3 corpses: detached ones (the battle removed the store object at death) exist only in SimAnimation. R3/R5 render:
    // muzzle flashes (shown while frame < until) and SURFACE animation events (foot plants).
    if (const sim::SimAnimation* a = session.animation())
        if (const sim::GameMode* top = host.modes().top(); top && tactical) {
            animated = true;
            corpses = render::snapshot_corpses(a->corpses(*top), host.frame());
            muzzles = render::snapshot_muzzles(a->muzzles(*top), host.frame());
            foot_plants = render::snapshot_foot_plants(a->events(*top));
        }
#endif
    in.corpses = corpses;
    in.muzzles = muzzles;
    in.foot_plants = foot_plants;
    // vis1 t06 (ABILITY_PARTICLES): ability target / status particles.
    in.ability_fx = &ability_fx_;
    in.status_bones = status_bones_;
    in.target_poses = &target_poses_;  // #734 Earthquake / Telekinesis target poses
    in.types = types_;
    if (!render::fill_snapshot(host, view ? &*view : nullptr, in, *snap, pf)) return;
    if (animated) {
        stats_.corpses += static_cast<uint32_t>(corpses.size());
        // a death clone (the dying unit's own-type clone included) is a store object that plays the death
        // and stays until its corpse is done, so it is drawn through the store path, never as a detached corpse.
        for (const render::SnapshotObject& o : snap->objects)
            if ((o.flags & render::kSnapDeathClone) != 0 && (o.flags & render::kSnapDrawable) != 0) ++stats_.corpses;
        stats_.muzzles += snap->muzzles.size();
    }
    if (captured_any_ && snap->tick > last_tick_) pending_ticks_ += static_cast<uint32_t>(snap->tick - last_tick_);
    captured_any_ = true;
    last_tick_ = snap->tick;
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
    const anim::AnimWorld* world = nullptr;
#ifdef ALAMO_SIM_HAVE_ANIM
    if (const sim::SimAnimation* a = session.animation())
        if (const sim::GameMode* top = host.modes().top()) world = a->find_world(*top);
#endif
    poses_.update(world, pf);
#endif
    stats_.objects = static_cast<uint32_t>(snap->objects.size());
    stats_.effects = static_cast<uint32_t>(snap->effects.size());
    stats_.fog = snap->fog != nullptr;
    buffer_.publish(std::move(snap));
}

void BattleView::prepare(GpuCore& gpu, float alpha) {
    gpu.streamer->update();
    main.clear();
    sky.clear();
    bg_.clear();
    const render::SnapshotBuffer::Pair p = buffer_.latest();
    if (p.curr && scene_) {
        render::interpolate(p.prev.get(), *p.curr, alpha, render::InterpMode::Smooth, frame_);  // alpha 1 = the current snapshot (Original)
#ifdef ALAMO_PARTICLES_HAVE_SIM
        // #733 WIND_DISTURBANCE: the latest tick's records push the particles of 0x31 + 0x44 emitters.
        if (prender_.initialized()) prender_.set_wind_disturbances(render::wind_disturbances(p.prev.get(), *p.curr, table_));
#endif
        models_->request(frame_);
        if (blocking_models_) gpu.streamer->finish_pending();
        builder_->set_blob_shadow_detail(space_ ? -1 : shadow_detail_);  // blob types drop their shadow volume
        builder_->set_hover(hover_ ? static_cast<objects::ObjectId>(hover_) : objects::kNoObjectId, hover_scale_);  // mcx4 t14
        {  // drop the finished light effects, hand the rest to the builder
            const float one[3] = {1.0f, 1.0f, 1.0f};
            float scratch[3];
            std::erase_if(pulses_, [&](const auto& kv) { return !render::light_pulse_rgb(kv.second, pulse_now_, one, scratch); });
            builder_->set_light_pulses(pulses_.empty() ? nullptr : &pulses_, pulse_now_);
        }
        {  // #1343 the Find_Weakness mark's colour cycle (wall time)
            builder_->set_weakness_cycle(weak_color_, static_cast<float>(pulse_now_ * static_cast<double>(weak_speed_)), weak_darken_);
        }
        builder_->build(frame_, *models_, main, bg_, &istats_);
        // #1247 the waypoint flag models (0x3e240 [H]): one per waypoint of this frame's waypoint lines.
        if (!waypoint_flags_.empty() && !waypoint_flag_model_.empty())
            if (const render::GpuModel* fm = models_->named_model(waypoint_flag_model_))
                for (const render::Mat3x4& t : waypoint_flags_) {
                    render::Instance in;
                    in.model = fm;
                    in.transform = t;
                    main.push_back(in);
                }
        stats_.drawn = istats_.drawn;
        stats_.fog_hidden = istats_.fog_hidden;
        // --- R3/R5 render: decorations first (their footprint puffs / wakes join the particle pass) ---
        if (decorations_) {
            decorations_->update(frame_);
            decorations_->apply(scene_->world());
            stats_.decals = decorations_->stats().scorch_spawned;
        }
        // --- end R3/R5 render ---
        // vis1 t02 (WEATHER_VISUALS §4): object blob shadows on the terrain (land; the type's Blob_Shadow_* fields).
        if (!space_) {
            blob_shadows_.build(frame_, table_, shadow_detail_, beam_bone_, shadow_blobs_);  // set below with the selection circles
        }
        // R5 ability beams: the frame's tractor / energy / super laser / zap records with world endpoints (render pass: transparent bucket)
        if (beams_on_) {
            std::vector<render::BeamInstance> beams = render::beams_from_frame(frame_, &beam_styles_, beam_bone_);
            beams.insert(beams.end(), script_beams_.begin(), script_beams_.end());  // the script's lightning
            gpu.renderer.set_beams(beams, p.curr->tick);
            if (gpu.renderer.waypoint_texture() != waypoint_texture_ && !waypoint_texture_.empty())
                gpu.renderer.set_waypoint_texture(waypoint_texture_);  // #734
            gpu.renderer.set_waypoint_lines(waypoint_lines_);  // #319
        }
        gpu.renderer.set_lasers(builder_->lasers(), laser_k_);  // the frame's laser projectiles (Transparent bucket, main scene)
        stats_.lasers_peak = std::max(stats_.lasers_peak, static_cast<uint32_t>(builder_->lasers().size()));
        stats_.model_projectiles_peak = std::max(stats_.model_projectiles_peak, istats_.projectiles_drawn - istats_.projectiles_lasers);
#ifdef ALAMO_PARTICLES_HAVE_SIM
        if (pattach_) {
            // the frame's world effects (Base_Shield_Penetration_Particle) join the decoration effects.
            std::span<const render::SimWorldEffect> world =
                decorations_ ? decorations_->effects() : std::span<const render::SimWorldEffect>();
            if (!frame_.world_effects.empty()) {
                world_fx_.assign(world.begin(), world.end());
                world_fx_.insert(world_fx_.end(), frame_.world_effects.begin(), frame_.world_effects.end());
                world = world_fx_;
            }
            render::particles::sync_sim_frame(*pattach_, frame_, table_, *models_, *builder_, pose_fn_ ? &pose_fn_ : nullptr, &popt_,
                                              world);
            sync_weather_emitter();  // before the update that spawns its particles
            pworld_->update(render::particles::ParticleWorld::tick_delta(pending_ticks_));
            pending_ticks_ = 0;
            stats_.particles_spawned = pworld_->stats().spawned;
        }
#endif
    }
    // Selection circles (P2): the blob's own material. Space: a flat blob instance at the unit. Land (#315): a terrain
    // shadow blob draped over the grid (retail's alTerrainShadowBlob), drawn after the object blob shadows of the same
    // material table (WorldRenderer decorations: the material's BlobStencilMasked passes).
    if (scene_ && !space_) {
        scene_blobs_.assign(shadow_blobs_.begin(), shadow_blobs_.end());
        for (const ui::SelectionBlob& b : blobs_) {
            const uint32_t idx = selection_material(b.material);
            if (idx < blob_mats_.size()) scene_blobs_.push_back(ui::selection_ground_blob(b, idx));
        }
        scene_->set_shadow_blobs(scene_blobs_);
    } else if (scene_ && !blobs_.empty()) {
        for (const ui::SelectionBlob& b : blobs_) {
            render::GpuModel* m = selection_model(gpu, b.material);
            if (!m) continue;
            gpu.renderer.make_resident(*m);
            main.push_back(ui::selection_blob_instance(*m, b));
        }
    }
    // R5 sensor jamming (ABILITY_VISUALS 3): radius blobs of the allied jammers (jam_fx.hpp), flat at the jammer's height
    // (land: the ground under it). The Owner_Particle_Effect jammers use the particle pass above (SnapshotEffect).
    if (scene_ && p.curr && !frame_.jamming.jammers.empty()) {
        const render::TextureSource jam_tex = [&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); };
        std::function<float(float, float)> ground;
        if (!space_) {
            const terrain::MapData* map = &scene_->map();
            ground = [map](float x, float y) { return map->terrain.sample_height(x, y); };
        }
        jam_models_.build(gpu.renderer, jam_tex, frame_, ground, main);
    }
    // cu9g (HUD_GAPS §9.5): the bombing-run targeting blob at the ground point under the cursor (land only; green / red).
    if (scene_ && bombing_blob_ && !space_) {
        const render::TextureSource blob_tex = [&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); };
        const terrain::MapData* map = &scene_->map();
        const std::function<float(float, float)> ground = [map](float x, float y) { return map->terrain.sample_height(x, y); };
        jam_models_.build_blobs(gpu.renderer, blob_tex, std::span<const render::JamBlob>(&*bombing_blob_, 1), ground, main);
    }
    // #1280 (0x35280 / 0x2ee40 [H]): the ability rings, flat on the terrain (land only).
    if (scene_ && !ability_rings_.empty() && !space_) {
        const render::TextureSource blob_tex = [&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); };
        const terrain::MapData* map = &scene_->map();
        const std::function<float(float, float)> ground = [map](float x, float y) { return map->terrain.sample_height(x, y); };
        jam_models_.build_blobs(gpu.renderer, blob_tex, ability_rings_, ground, main);
    }
    // vis1 t08 (ABILITY_PARTICLES §8): the Heal_Range_Blob_Material square under a selected Force_Healing owner of the local
    // player (set_heal_selection; none while a cinematic hides the HUD).
    if (scene_ && p.curr && !frame_.jamming.heal_blobs.empty() && !heal_sel_.empty()) {
        const std::vector<render::JamBlob> heal = render::heal_range_blobs(frame_, heal_sel_, local_);
        if (!heal.empty()) {
            const render::TextureSource blob_tex = [&gpu](std::string_view n, assets::TextureRole role) { return gpu.cache->texture(n, role); };
            std::function<float(float, float)> ground;
            if (!space_) {
                const terrain::MapData* map = &scene_->map();
                ground = [map](float x, float y) { return map->terrain.sample_height(x, y); };
            }
            jam_models_.build_blobs(gpu.renderer, blob_tex, heal, ground, main);
        }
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
    const terrain::MapData* map = scene_ && !space_ ? &scene_->map() : nullptr;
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
void BattleView::pre_frame() {
    if (!scene_) return;
    const render::SnapshotBuffer::Pair p = buffer_.latest();
    if (!p.curr || p.curr->tick == fog_tick_) return;  // once per new snapshot
    fog_tick_ = p.curr->tick;
    if (p.curr->fog && !fow_render_hidden_) fog_.update(scene_->world(), *p.curr->fog, space_);
    else if (fog_.active()) fog_.update(scene_->world(), render::FogFrameInput{}, space_);
    if (blocking_models_) scene_->world().finish_fow_upload();  // scripted runs: this snapshot's fog draws this frame
    stats_.fog_drawn = fog_.active();
}

// --- R3/R5 render ---
void BattleView::set_space_reinforcement_overlay(bool on) {
    if (fog_.space_reinforce() == on) return;
    fog_.set_space_reinforce(on);
    fog_tick_ = ~uint64_t{0};  // re-convert (palette 3) at the next pre_frame
}
// --- end R3/R5 render ---

float BattleView::type_radius(objects::TypeIndex t) {
    if (!models_ || t >= table_.size()) return 0.0f;
    const render::GpuModel* m = models_->type_model(t);
    if (!m) return 0.0f;
    return m->drawn_sphere().radius * table_[t].scale;
}

ui::Vec3 BattleView::type_half_extents(objects::TypeIndex t, bool scaled) {
    if (!models_ || t >= table_.size()) return {};
    const render::GpuModel* m = models_->type_model(t);
    if (!m) return {};
    const assets::Aabb b = m->drawn_bounds();
    if (!b.valid()) return {};
    const float s = 0.5f * (scaled ? table_[t].scale : 1.0f);
    return {(b.max.x - b.min.x) * s, (b.max.y - b.min.y) * s, (b.max.z - b.min.z) * s};
}

bool BattleView::world_box(const render::SnapshotObject& o, ui::Vec3& center, ui::Vec3 (&axes)[3]) {
    if (!models_ || o.type >= table_.size()) return false;
    const render::GpuModel* m = models_->type_model(o.type);
    if (!m) return false;
    const assets::Aabb b = m->drawn_bounds();
    if (!b.valid()) return false;
    const assets::Mat3x4 xf = render::object_transform(o, table_[o.type].scale);
    const assets::Float3 c = xf.transform_point({0.5f * (b.min.x + b.max.x), 0.5f * (b.min.y + b.max.y), 0.5f * (b.min.z + b.max.z)});
    center = {c.x, c.y, c.z};
    const assets::Float3 h{0.5f * (b.max.x - b.min.x), 0.5f * (b.max.y - b.min.y), 0.5f * (b.max.z - b.min.z)};
    const assets::Float3 ax[3] = {xf.transform_dir({h.x, 0, 0}), xf.transform_dir({0, h.y, 0}), xf.transform_dir({0, 0, h.z})};
    for (int i = 0; i < 3; ++i) axes[i] = {ax[i].x, ax[i].y, ax[i].z};
    return true;
}

bool BattleView::bone_world(const render::SnapshotObject& o, std::string_view name, assets::Mat3x4& out) {
    if (!models_ || o.type >= table_.size() || name.empty()) return false;
    const render::GpuModel* m = models_->type_model(o.type);
    if (!m || !m->asset) return false;
    const int32_t bone = m->asset->skeleton.find(name);
    if (bone < 0) return false;
    std::span<const assets::Mat3x4> pose;
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
    pose = poses_.pose(o.id, m->asset->skeleton.size());
#endif
    out = render::attachment_transform(*m->asset, render::object_transform(o, table_[o.type].scale), pose, bone);
    return true;
}

void BattleView::bombard_tick(std::span<const sim::TacticalBattle::BombardFlashEvent> shots) {
    const ui::Vec3 look = camera_.look_at();
    bombard_.step(look.x, look.y);
    for (const sim::TacticalBattle::BombardFlashEvent& e : shots)
        bombard_.add({e.at.x, e.at.y, e.at.z}, {e.color.x, e.color.y, e.color.z}, e.intensity,
                     static_cast<int32_t>(static_cast<float>(galactic::econ::kFramesPerSecond) * e.seconds));  // FPS x seconds (0x140b0a340) [M]
}

void BattleView::use_scene(GpuCore& gpu) {
    if (!scene_) return;
    render::Lighting lit = scene_->lighting();
    render::apply_fog_plane_alpha(lit, weather_.active ? weather_.fog_alpha : 0.0f);  // vis1 t01 (WEATHER_VISUALS §3)
    lit.flash = lightning_.light();                                                  // vis1 t01 (§2)
    lit.bombard = bombard_.lights();                                                 // #314
    lit.fog_enabled = lit.fog_enabled && fog_master_ && fog_distance_;  // Enable_Fog / Enable_Distance_Fog (false = no fog)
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

}  // namespace alamo::game
