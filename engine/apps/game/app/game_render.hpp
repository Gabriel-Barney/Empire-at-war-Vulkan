// alamo_game render side (P host): the GPU objects shared by every scene, the galactic map view (R2) and the battle
// view (R1 + R3 + R4 + R5 over a running S10 battle). Both views only read the sim through immutable snapshots taken
// between ticks (capture*), so the per-tick CRC is the same with presentation on or off.
#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/assets/asset_cache.hpp"
#include "alamo/game/battle_fx.hpp"  // lobbing charge-up cues
#include "alamo/game/galactic_panel_capture.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/script_cinematics.hpp"  // mcx6 t05
#include "alamo/jobs/job_system.hpp"
#include "alamo/render/fleet.hpp"
#include "alamo/render/ability_fx.hpp"  // vis1 t06 ability target / status particles
#include "alamo/render/beams.hpp"       // R5 ability beams
#include "alamo/render/blob_shadows.hpp"  // vis1 t02 object blob shadows
#include "alamo/render/fog_view.hpp"
#include "alamo/render/reinforce_mask.hpp"
#include "alamo/render/galactic/galactic_snapshot.hpp"
#include "alamo/render/galactic/galactic_view.hpp"
#include "alamo/render/galactic/planet_portrait.hpp"
#include "alamo/render/jam_fx.hpp"  // R5 sensor jamming blobs
#include "alamo/render/map_scene.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/render/scene_anim.hpp"  // R3/R5 render: T6 scene models
#include "alamo/render/sim_beams.hpp"
#include "alamo/render/sim_decorations.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/render/transient_effects.hpp"
#include "battle_capture.hpp"
#include "alamo/render/sim_view.hpp"
#include "alamo/render/battle_frame.hpp"
#include "alamo/render/surface_fx.hpp"
#include "alamo/render/bombard_flash.hpp"
#include "alamo/render/weather_fx.hpp"  // vis1 t01 weather emitter / lightning / fog plane
#include "alamo/rhi/rhi.hpp"
#include "alamo/render/frame_fade.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/tactical/abilities/space_fields.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/hud_renderer.hpp"
#include "alamo/ui/picking.hpp"
#include "alamo/ui/hud_markers.hpp"  // #319 HudWaypointLine
#include "alamo/ui/selection_blob.hpp"
#include "alamo/render/anim/anim_pose_cache.hpp"
#ifdef ALAMO_PARTICLES_HAVE_SIM
#include "alamo/render/particles/particle_attach.hpp"
#include "alamo/render/particles/particle_data.hpp"
#include "alamo/render/particles/particle_gpu.hpp"
#include "alamo/render/particles/particle_sim.hpp"
#include "alamo/render/particles/particle_sim_attach.hpp"
#endif

namespace alamo::sim {
class BattleReadView;
}

namespace alamo::game {

inline constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
inline constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;

// Per frame-in-flight colour (RGBA8, world + HUD) and depth (HUD 3D shells) images; one readback buffer for PNGs.
struct FrameTargets {
    struct Slot {
        rhi::Image color, depth;
    };
    std::vector<Slot> slots;
    rhi::Buffer readback;
    uint32_t width = 0, height = 0;
    bool create(rhi::Allocator& a, uint32_t slots, uint32_t w, uint32_t h);
    void destroy(rhi::Allocator& a);
};

// Renderer + HUD pass + asset streaming, shared by the galactic and battle views.
class GpuCore {
public:
    bool init(rhi::Context& ctx, const GameData& data, jobs::JobSystem& js, const std::string& cache_dir, std::string* err);
    void shutdown();
    // Declared before renderer users so their final waits run before pool shutdown.
    std::unique_ptr<jobs::JobSystem> render_pool;
    jobs::JobSystem* simulation = nullptr;
    rhi::Context* ctx = nullptr;
    rhi::Allocator alloc;
    rhi::Uploader up;
    rhi::FrameRing ring;
    rhi::GpuTimer timer;
    rhi::Breadcrumbs crumbs;  // #1962: every frame's GPU passes, for the report of a lost device
    render::FrameFade frame_fade;  // #66 FrameEffectAlpha over the battle world
    render::Renderer renderer;
    ui::HudRenderer hud;
    std::unique_ptr<render::EffectCache> effects;
    std::unique_ptr<assets::AssetCache> cache;
    std::unique_ptr<render::ModelStreamer> streamer;
    std::unique_ptr<render::GameTypeResolver> resolver;
    jobs::JobSystem* js = nullptr;
    bool serial_frames = false;  // frame work only, never disables streaming
    const GameData* data = nullptr;
};

// Presentation-only scene counters sampled by the frame-time profiler (frame_overlay.hpp).
struct ProfileSceneStats {
    uint32_t units = 0;           // tactical objects or galactic planets + fleets
    uint32_t particles = 0;       // live particle count
    uint32_t pending_assets = 0;  // models / terrain / water / particle textures still streaming
};

// ---- galactic map -------------------------------------------------------------------------------------------
class GalacticView {
public:
    void init(GpuCore& gpu, const GameData& data, std::vector<render::FactionColor> colors, render::RouteLineStyle style);
    struct StartInfo {
        render::GalacticPalette palette;
        render::GalacticViewOptions view_options;
        int32_t local_player = 0;
        std::string local_faction;
        ui::CameraBox bounds{};
        Vec3 start_look_at{};
    };
    void attach(const galactic::GalacticSim& sim, int32_t local_player);  // palette, builder, camera start
    void attach_from_info(const StartInfo& info);
    void accept_published(std::shared_ptr<const render::GalacticSnapshot> snap, bool discontinuity = false);
    const std::vector<render::FactionColor>& faction_colors() const { return colors_; }
    const render::CorruptionPathSettings& corruption_path() const { return corruption_path_; }
    // #468: the palette and route classes of IDC_SIMPLIFIED_FACTION_COLORS (`c.on`); rebuilt when `on` changes, used
    // from the next capture. Returns true when `c.on` changed.
    bool set_simplified_colors(const galactic::GalacticSim& sim, const render::SimplifiedColors& c);
    // #2045: the same, built on the dedicated SimOwner (set_dedicated_campaign_simplified_colors) with no galaxy here.
    struct PaletteUpdate {
        render::GalacticPalette palette;
        render::SimplifiedColors simplified;
        std::vector<uint8_t> friendly;
    };
    void apply_palette(PaletteUpdate u);
    bool simplified_on() const { return simplified_.on; }
    // #727 the galactic game's pause for the next prepare() (Animate_During_Galactic_Mode_Pause, render::GalacticPauseClock).
    void set_paused(bool paused) { paused_ = paused; }
    // #1027 the pending-battle planet (object id, 0 = none) for the next prepare(): it runs the red colour cycle
    // (render::GalacticSelection::cycle_planet).
    void set_battle_planet(uint32_t planet) { battle_planet_ = planet; }
    void capture(const sim::SimHost& host);                               // after every tick (const reads)
    void capture_session(const GameSession& session, const GalacticSessionCaptureInputs& in);
    // frame thread (now_s: wall clock, particles). GALAXY_MAP_PRESENTATION §3: `selected_planet` (planet object id, 0 =
    // none) and the camera (`cam`, null = the builder's default) drive the selection model (GalacticSceneBuilder::set_selection).
    void prepare(float alpha, double now_s = -1.0, uint32_t selected_planet = 0, const ui::CameraParams* cam = nullptr);
    void use_scene(GpuCore& gpu);                                         // lighting / fade / hooks for galactic frames
    void destroy();
    bool attached() const { return builder_ != nullptr; }
    // Particle detail option (0..1, ANIM_PARTICLES B.4): active slots of every emitter (presentation only).
    void set_particle_detail(float detail) {
        if (pworld_) pworld_->set_detail(detail);
    }

    ui::GalacticCameraController& camera() { return camera_; }
    const ui::GalacticCameraController& camera() const { return camera_; }
    // the fleet drag preview segments of the next prepare() (GalacticSceneBuilder::set_drag_lines).
    void set_drag_lines(std::vector<render::GalacticDragLine> lines) {
        if (builder_) builder_->set_drag_lines(std::move(lines));
    }
    // The camera's planet box (ui::galactic_scroll_box; the camera widens it by 15 %).
    void set_camera_bounds(const ui::CameraBox& b) { camera_.set_bounds(b); }
    // #1245 the planet of the last zoom_to_planet (0 / kNoObjectId: none): its starbase spins in the close-up.
    void set_zoom_planet(uint32_t id) { zoom_planet_ = id ? static_cast<objects::ObjectId>(id) : objects::kNoObjectId; }
    ui::CameraParams camera_params(uint32_t w, uint32_t h) const;
    const render::GalacticFrame& frame() const { return frame_; }
    std::shared_ptr<const render::GalacticSnapshot> latest_snapshot() const { return buffer_.latest().curr; }
    const render::GalacticTypeTable& types() const { return types_; }
    const render::GalacticPalette& palette() const { return palette_; }
    const render::GalacticSceneBuilder* builder() const { return builder_.get(); }
    // Picking: planets (planet radius) and fleets (at their draw position) of the current frame.
    std::vector<ui::PickSphere> pick_items() const;
    Vec3 fleet_position(const render::GalacticFleetSnap& f) const;
    // Object id of the planet the fleet `fleet_id` orbits this frame (0: in transit / unknown).
    uint32_t fleet_planet_id(uint32_t fleet_id) const;
    float planet_radius(objects::TypeIndex t) const;
    bool settled() const;
    ProfileSceneStats profile_stats() const;
    // Planet portraits ("planet_portrait:<type>" image pages: Planet Info IDC_PLANET_ICON, the battle load screen's
    // planet icon). Own GalacticModels so they also render while the galaxy is not drawn (battle load). Frame thread,
    // after Uploader::record_acquires and outside any render pass.
    void record_portraits(rhi::Frame& frame, VkCommandBuffer cmd);
    render::PlanetPortraits* portraits() { return portraits_.get(); }
    // #331 the galactic ability activation's visuals (0x48e4d0, galactic_ability_fx.hpp; wall time `now`).
    // start_light_pulse: an object light effect (render::start_light_pulse: kept while one runs); the planets show it.
    void start_light_pulse(uint64_t id, render::LightPulse p, double now) { (void)render::start_light_pulse(pulses_, id, p, now); }
    // A one-shot particle of the Particle type `type` (its Galactic_Model_Name) attached to the planet with object id
    // `planet` at the first of `bones` its model has, else ROOT (GalacticSceneBuilder::planet_attach_transform); its
    // system is released `lifetime_frames` galactic mode frames after `start_frame` (the particle object's removal; none =
    // now). False when not shown (its life is over, no such planet this frame, no particle model, no particle renderer). `lua`: a Lua Attach_Particle_Effect with no
    // bone, placed by GalacticSceneBuilder::planet_lua_effect_transform.
    bool spawn_planet_particle(std::string_view type, uint32_t planet, std::span<const std::string> bones, int32_t lifetime_frames,
                               std::optional<int32_t> start_frame = {}, bool lua = false);

    std::vector<render::Instance> main, background;
    render::RecordOptions ropt;

private:
    std::map<uint64_t, render::LightPulse> pulses_;  // #331 running object light effects
    render::GalacticParticleLifetimes timed_fx_;  // spawn_planet_particle's systems
    render::GalacticTypeTable types_;
    render::GalacticPalette palette_;
    render::GalacticSnapshotBuffer buffer_;
    std::unique_ptr<render::GalacticModels> models_;
    std::unique_ptr<render::GalacticSceneBuilder> builder_;
    std::unique_ptr<render::GalacticModels> portrait_models_;
    std::unique_ptr<render::PlanetPortraits> portraits_;
    render::GalacticFrame frame_;
    std::vector<render::FactionColor> colors_;
    render::RouteLineStyle style_;
    render::SimplifiedColors simplified_;  // #468 (set_simplified_colors)
    render::CorruptionPathSettings corruption_path_;  // FIXPASS_GALACTIC §3.2 (GameConstants)
    float cycle_speed_ = 5.0f, cycle_darken_ = 0.5f;   // GUI_Cycle_Speed / GUI_Darken_Level
    float planet_fade_ = 0.5f;                         // GUI_Planet_Fade_Duration (#1244; FoC 0.5)
    uint32_t battle_planet_ = 0;                       // #1027 set_battle_planet
    uint32_t cycle_planet_ = 0;                        // the pending-battle planet the cycle started for
    double cycle_t0_ = 0.0;
    render::GalacticPauseClock pause_clock_;  // #727
    bool paused_ = false;
    ui::GalacticCameraController camera_;
    GpuCore* gpu_ = nullptr;
    int32_t local_ = -1;  // fog viewpoint (attach)
    std::vector<int32_t> route_owners_;  // #1067 per planet row the owner last seen (planet data +0x9c stand-in), -1 none
    // Underworld corruption smoke (render agent host ask 3): the galactic map's own particle world; the effects of
    // galactic_corruption_effects are synced by key every frame (each Particle type's Galactic_Model_Name).
    render::GalacticCorruptionSettings corruption_;
    render::GalacticStationSpin station_spin_;  // #1245
    objects::ObjectId zoom_planet_ = objects::kNoObjectId;  // set_zoom_planet
    double spin_last_s_ = -1.0;  // the station spin's last wall time
    render::GalacticCorruptionLineGrowth corruption_lines_;  // #1215 per-line grow fractions
    std::vector<render::GalacticCorruptionEffect> corruption_fx_;
    double last_frame_s_ = -1.0;
#ifdef ALAMO_PARTICLES_HAVE_SIM
    std::unique_ptr<render::particles::ParticleWorld> pworld_;
    std::unique_ptr<render::particles::ParticleLibrary> plib_;
    render::particles::ParticleRenderer prender_;
    std::unique_ptr<render::particles::ProxyAttachments> pattach_;
#endif
};

// ---- battle -------------------------------------------------------------------------------------------------
struct BattleViewStats {
    // corpses: detached corpses + drawable death-clone objects, summed over captures.
    uint32_t objects = 0, drawn = 0, fog_hidden = 0, effects = 0, corpses = 0;
    uint64_t particles_spawned = 0;
    bool fog = false, fog_drawn = false;
    uint64_t decals = 0;
    uint64_t muzzles = 0;  // muzzle flashes handed to the snapshots (sum over captures; R3 attack row)
    uint32_t lasers_peak = 0;  // most laser projectiles handed to the renderer in one frame (playtest R1)
    // most model projectiles (Projectile_Custom_Render 0, e.g. Thrawn's Revenge's Proj_Space_Laser_*.alo) drawn in one frame
    uint32_t model_projectiles_peak = 0;
    size_t last_copy_bytes = 0;
    double last_copy_ms = 0.0;
};

struct BattleOverlayFrame;

class BattleView {
public:
    // Loads the battle's map scene (terrain / water / sky; placements off - the battle's objects replace them).
    // #1910 (11a): immutable setup facts extracted on the simulation owner so BattleView can start without reading GameSession.
    struct StartInfo {
        struct SpaceFieldObj {
            int32_t id = 0;
            objects::TypeIndex type = objects::kNone;
            float x = 0.0f, y = 0.0f;
        };
        struct LandPassabilitySnapshot {
            uint32_t width = 0, height = 0;
            std::vector<uint32_t> effective;
            bool passable_world(float x, float y, uint32_t mask) const {
                if (effective.empty() || width == 0 || height == 0) return true;
                const int32_t cx = tactical::movement::world_to_cell(x);
                const int32_t cy = tactical::movement::world_to_cell(y);
                const uint32_t cell =
                    (cx >= 0 && cy >= 0 && static_cast<uint32_t>(cx) < width && static_cast<uint32_t>(cy) < height)
                        ? effective[static_cast<size_t>(cy) * width + static_cast<size_t>(cx)]
                        : tactical::movement::kOutOfRangeCell;
                return tactical::movement::passable(cell, mask);
            }
        };
        int32_t local_player = 0;
        bool space = true;
        bool standalone = false;
        bool skirmish_rules = false;  // a campaign battle that starts under the story reward SKIRMISH_RULES (owner colours only)
        bool fleet_groups_option = false;
        uint32_t terrain_env_count = 0;
        uint32_t terrain_type = 0;
        uint32_t env_wanted = 0;
        std::string map;
        std::string skirmish_map;
        std::string local_faction;
        int32_t faction_icon = 3;
        uint32_t battle_planet_type = galactic::kNoIndex;
        std::string battle_planet_map_name;
        std::vector<std::string> player_factions;
        std::vector<uint8_t> skirmish_colors;
        std::vector<uint32_t> owner_factions;
        uint32_t neutral_faction = UINT32_MAX;
        ui::Rgba8 radar_neutral_color{128, 128, 128, 255};
        ui::Rgba8 local_drag_color{255, 255, 255, 255};
        std::vector<ui::Rgba8> selection_colors;
        std::vector<std::string> space_selection_blobs;
        std::vector<std::string> land_selection_blobs;
        std::vector<std::string> land_garrison_selection_blobs;
        std::vector<tactical::abilities::SpaceField> space_fields;
        std::vector<SpaceFieldObj> space_field_objects;
        std::vector<uint8_t> land_terrain_material;
        LandPassabilitySnapshot land_passability;
        tactical::Aabb bounds{};
        Vec3 start_look_at{};
    };
    static bool capture_start_info(const GameSession& session, StartInfo& out, std::string* err = nullptr);

    bool start_from_info(GpuCore& gpu, const GameData& data, const StartInfo& info, uint32_t width, uint32_t height,
                         std::string* err = nullptr, std::span<const ui::HudTypeInfo> hud_types = {}, const ui::HudConstants* hud_consts = nullptr);
    void stop(GpuCore& gpu);
    bool active() const { return scene_ != nullptr; }
    const std::string& map() const { return start_info_.map; }
    // Particle detail option (0..1, ANIM_PARTICLES B.4): active slots of every emitter (presentation only).
    void set_particle_detail(float detail) {
        if (pworld_) pworld_->set_detail(detail);
    }
    // shadow detail of the object blob shadows (render::blob_shadow_mode; 0 = Off, kPortShadowDetailOn = On).
    void set_shadow_detail(int32_t detail) { shadow_detail_ = detail; }
    // GameConstants Object_Visual_Status_Particle_Attach_Bone_Names (stun / infection particle bones).
    void set_status_particle_bones(std::string bones) {
        status_bones_ = std::move(bones);
        if (capture_) capture_->set_status_particle_bones(status_bones_);
    }
    // #734 GameConstants Earthquake_Shake_* / Telekinesis_* (the drawn target poses, apply_battle_target_poses).
    void set_target_pose_constants(const render::TargetPoseConstants& c) {
        target_poses_ = c;
        if (capture_) capture_->set_target_pose_constants(c);
    }
    // the weather the last capture read (land battles; inactive otherwise).
    const render::WeatherView& weather() const { return weather_; }
    // Scripted runs: every model the frame requests is loaded and resident before it is built (ModelStreamer::
    // finish_pending), so a new type's first drawn frame and its particles do not depend on load timing; likewise each
    // snapshot's fog texture (WorldRenderer::finish_fow_upload).
    void set_blocking_models(bool on) { blocking_models_ = on ? Blocking::Always : Blocking::Off; }
    // #2286: the models of the battle's first frame at least (a battle that shows without a load screen).
    void block_first_frame() {
        if (blocking_models_ == Blocking::Off) blocking_models_ = Blocking::FirstFrame;
    }
    void capture(const GameSession& session, bool capture_full_hud = false);  // after every battle tick (const reads)
    BattleCaptureOutput capture_tick(const GameSession& session, bool show_path_lines = false,
                                     bool capture_full_hud = false);
#ifdef ALAMO_GAME_HAVE_CONTROLS
    std::shared_ptr<const TacticalHudCopy> focus_hud(const GameSession& session, HudFocus focus);
    // #1910 (11a): inline reduced capture that retains the TacticalHudCopy cost alongside BattleCapture.
    BattleCaptureOutput capture_with_hud(const GameSession& session, const TacticalHudView& hud_view);
#endif
    // Accepts an immutable publication built on a dedicated simulation owner thread.
    void accept_published(const BattleCaptureOutput& res);
    // #1911 (04b): drains pending transient events while minimized, preserving accumulated particle steps.
    void drain_minimized();
    render::SnapshotExchange& exchange() { return exchange_; }
    std::shared_ptr<const render::SnapshotTypeTable> pinned_table() const { return table_; }
    std::shared_ptr<const render::BeamStyleTable> pinned_beam_styles() const { return beam_styles_; }
    int32_t local_player() const { return start_info_.local_player; }
    const StartInfo& start_info() const { return start_info_; }
    const std::string& status_bones() const { return status_bones_; }
    const render::TargetPoseConstants& target_poses() const { return target_poses_; }
    void pre_frame(const BattleOverlayFrame& overlays);  // before begin_frame (fog uploads)
    void prepare(GpuCore& gpu, float alpha);
    void use_scene(GpuCore& gpu);
    // World bounding radius of a type (drawn bounding sphere of its model x Scale_Factor); 0 until the model is loaded.
    float type_radius(objects::TypeIndex t);
    // half-extents of the type's drawn model box x Scale_Factor (TSW firing shot E, legacy docs/re/TSW_PLANET_DESTROY.md §11.2
    // [M: the model box]); zero until the model is loaded. `scaled` false: without Scale_Factor (#1069, the radar field box).
    ui::Vec3 type_half_extents(objects::TypeIndex t, bool scaled = true);
    bool models_finished() const { return !models_ || models_->all_finished(); }  // every model asked for is loaded or failed
    // #1069: the renderer draws a fog ghost for object `id` (render::SimInstanceBuilder::has_ghost).
    bool has_fog_ghost(objects::ObjectId id) const { return builder_ && builder_->has_ghost(id); }
    // #1121 (the record anchor 0x2e7fd0 [H]): drawn object `o`'s model box in the world - its centre and its three half
    // axes through the object's transform x Scale_Factor; false until the model is loaded.
    bool world_box(const render::SnapshotObject& o, ui::Vec3& center, ui::Vec3 (&axes)[3]);
    // #571 (the battle cam's hardpoint shot): the world transform of bone `name` of drawn object `o` on its type's model,
    // in its current pose (the bind pose without one), x Scale_Factor; false until the model is loaded or without that
    // bone.
    bool bone_world(const render::SnapshotObject& o, std::string_view name, assets::Mat3x4& out);
    float load_progress() const;
    bool settled(const render::DrawStats& ds) const;
    ProfileSceneStats profile_stats() const;

    ui::TacticalCameraController& camera() { return camera_; }
    ui::CameraParams camera_params(uint32_t w, uint32_t h) const;
    const render::InterpolatedFrame& frame() const { return composer_.frame; }
    std::shared_ptr<const render::SimSnapshot> latest_snapshot() const {
        const auto p = exchange_.acquire();
        return p.curr ? p.curr->snapshot : nullptr;
    }
    std::shared_ptr<const render::PublishedSnapshot> latest_publication() const { return exchange_.acquire().curr; }
    // The publication this frame draws, pinned by pre_frame().
    const std::shared_ptr<const render::PublishedSnapshot>& drawn_publication() const { return active_frame_.curr; }
    const render::SnapshotTypeTable& table() const { return *table_; }
    // #1537: per-player owner colours (campaign Factions.xml <Color>, or simplified Player_Color / Enemy_Color; not the hulls);
    // empty leaves skirmish MP_Color_* / neutral fallback in place. Copy-on-write so pinned tables stay immutable.
    void set_owner_display_colors(std::vector<std::optional<materials::float4>> c);
    const render::MapScene* scene() const { return scene_.get(); }
    bool space() const { return start_info_.space; }
    const BattleViewStats& stats() const { return stats_; }
    float clear_color(int i) const;
    // the object under the cursor (0 = none), brightened by Mouse_Over_Highlight_Scale. Set before prepare().
    void set_hover(uint32_t id) { hover_ = id; }
    uint32_t hover() const { return hover_; }
    // #314 (docs/re/BOMBARD_FLASH.md): after each sim tick: steps the bombardment lights around the camera's look-at
    // (0x52aa50), then adds this tick's new ones (0x52a110; life = 30 fps x seconds, truncated).
    void bombard_tick(std::span<const sim::BattleRecords::BombardFlashEvent> shots);
    // ui2 t08 (legacy docs/re/STORY_PRESENTATION_LUA.md 4.1 / 4.2): the story script's Play_Lightning_Effect bolts of this frame (extra beams
    // drawn with the ability beams, lightning only) and its Enable_Fog / Enable_Distance_Fog switches (scene fog off when either
    // is false; the environment's own setting decides otherwise). Presentation only.
    void set_script_beams(std::vector<render::BeamInstance> beams) { script_beams_ = std::move(beams); }
    // #319 (legacy docs/re/UI.md 1.5, render/waypoint_lines.hpp): the waypoint lines of this frame drawn in the 3D scene with the
    // beams. draws_waypoint_lines(): the beam pass is up, so the host hands its waypoint lines here instead of the HUD.
    // set_waypoint_lines takes the HUD feed's lines: on land each point at the terrain height + 1 (0x3e9e0), the dash and
    // the scroll as given; the colour and texture are the original's. #1247: the WaypointFlagModelName model stands at every
    // point after the unit's (on the ground under the line). Set before prepare().
    bool draws_waypoint_lines() const { return beams_on_ && scene_ != nullptr; }
    bool draw_fog_of_war() const { return fog_settings_.draw_fow; }
    void set_draw_fog_of_war(bool show) {
        fog_settings_.draw_fow = show;
        reinforce_overlay_.sync.reset();
    }
    bool draw_distance_fog = true;
#ifdef ALAMO_DEV_TOOLS
    std::shared_ptr<BattleDebugRequest> debug;
#endif
    void set_fog_switches(bool master, bool distance) { fog_settings_.master = master; fog_settings_.distance = distance; }
    // #998 (legacy docs/re/STORY_PRESENTATION_LUA.md 2.1 / 2.7): the Lua cinematic camera clears the FOW render option: no
    // fog-of-war overlay while `hidden` (the fogged objects stay hidden). Re-applied at the next pre_frame.
    void set_fow_render_hidden(bool hidden) {
        if (hidden != fog_settings_.hide_fow) reinforce_overlay_.sync.reset();
        fog_settings_.hide_fow = hidden;
    }
    const render::FogRenderer& fog() const { return fog_; }
    // P1 move acknowledgement (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §2.3; presentation only): spawns the particle object type `type`
    // (a GameConstants GUI_*_Command_Ack_Effect value: the type's model for this mode, else `type` as a particle file) at
    // `p` scaled by `scale` (GUI_Move_Acknowledge_Scale_Land / _Space). `normal`: a GUI_Move_Command_Ack_Effect object (the
    // kind a double-click kills). False when nothing was spawned (unknown type, no particle renderer).
    bool spawn_move_ack(std::string_view type, ui::Vec3 p, float scale, bool normal);
    void preload_move_acks(std::span<const std::string> types);
    // The nearest live normal move ack to `p` (no radius) is removed silently (hidden, no linger). False when none.
    bool kill_nearest_move_ack(ui::Vec3 p);

    std::vector<render::Instance> main, sky;
    render::RecordOptions ropt;

private:
    GpuCore* gpu_ = nullptr;
    const objects::GameObjectTypes* types_ = nullptr;  // the lobbing XML tags
    render::TargetPoseConstants target_poses_;        // #734
    std::string status_bones_ = "B_HEAD, Turret_00, B_Turret_00, B_Turret, B_Turret_Base, ROOT";  // vis1 t06 (vanilla value)
    std::unique_ptr<BattleCapture> capture_;          // #1905 extracted snapshot producer
    // the battle's active environment at the last capture (TacticalBattle::environment_index); prepare()
    // re-applies it on the scene (MapScene::set_environment) and the particle wind when it changed.
    uint32_t env_wanted_ = 0;
    // #1906: immutable appearance inputs pinned from active_frame_.curr for the whole frame (never borrows GameSession).
    std::shared_ptr<const render::PublishedAppearance> active_appearance_;
    std::vector<render::BeamInstance> script_beams_;  // ui2 t08
    std::vector<render::WaypointLine> waypoint_lines_;  // #319
    render::BattleFrameComposer composer_;
    std::vector<render::Mat3x4> waypoint_flags_;        // #1247 this frame's flag transforms (set_waypoint_lines)
    struct FogSettings {
        bool master = true, distance = true, hide_fow = false;  // story switches
        bool draw_fow = true;
    } fog_settings_;
    void apply_environment();
    // vis1 t01 (WEATHER_VISUALS §1): the scenario emitter in the particle world, its intensity as the Detail scalar.
    void sync_weather_emitter();
    render::WeatherView weather_;
    render::LightningFlash lightning_;
    render::BombardFlashes bombard_;  // #314 the planetary bombardment lights (stepped per sim tick)
    std::chrono::steady_clock::time_point last_prepare_{};
    bool have_last_prepare_ = false;
    uint64_t weather_fx_ = 0;  // ParticleWorld::Handle of the weather emitter (0 = none)
    std::string weather_fx_name_;
    // object blob shadows (land).
    int32_t shadow_detail_ = render::kPortShadowDetailOn;
    StartInfo start_info_;
    enum class Blocking : uint8_t { Off, FirstFrame, Always } blocking_models_ = Blocking::Off;
    std::shared_ptr<const render::SnapshotTypeTable> table_ = std::make_shared<render::SnapshotTypeTable>();
    render::SnapshotExchange exchange_;
    render::SnapshotExchange::Pair active_frame_;
    render::TransientEffectCursor effect_cursor_;
    std::unique_ptr<render::MapScene> scene_;
    std::unique_ptr<render::StreamedSimModels> models_;
    std::unique_ptr<render::SimInstanceBuilder> builder_;
    uint32_t hover_ = 0;                              // set_hover
    const BattleOverlayFrame* overlays_ = nullptr;  // borrowed from pre_frame through prepare
    void set_waypoint_lines(std::span<const ui::HudWaypointLine> lines);
    void set_space_reinforcement_overlay(bool on);
    // #1343 the Find_Weakness mark's colour cycle: GUI_Cycle_Color / GUI_Cycle_Speed / GUI_Darken_Level
    std::vector<render::Instance> bg_;
    render::SimInstanceStats istats_;
    ui::TacticalCameraController camera_;
    render::FogRenderer fog_;
    render::SurfaceFxLibrary surface_fx_;
    std::unique_ptr<render::SimDecorations> decorations_;
    std::unique_ptr<render::SceneModelAnimator> scene_anim_;  // R3/R5 render: Model_To_Attach idle clips (T6)
    render::SimInstanceBuilder::PoseSource pose_fn_;
#ifdef ALAMO_PARTICLES_HAVE_SIM
    std::unique_ptr<render::particles::ParticleWorld> pworld_;
    std::unique_ptr<render::particles::ParticleLibrary> plib_;
    render::particles::ParticleRenderer prender_;
    std::unique_ptr<render::particles::ProxyAttachments> pattach_;
    render::particles::SimAttachOptions popt_;
#endif
    struct MoveAckFx {
        uint64_t handle = 0;  // ParticleWorld::Handle
        ui::Vec3 p{};
        bool normal = false;
    };
    std::vector<MoveAckFx> acks_;
    // selection blob models, uploaded on first use per material (index into blob_mats_; ok = false: the upload
    // failed, not retried).
    struct SelectionModel {
        uint32_t material = 0;
        render::GpuModel model;
        bool ok = false;
    };
    std::vector<terrain::ShadowBlobMaterial> blob_mats_;
    uint32_t blob_fallback_ = UINT32_MAX;  // the first Selection* material (UINT32_MAX: none)
    std::vector<std::unique_ptr<SelectionModel>> sel_models_;
    render::GpuModel* selection_model(GpuCore& gpu, const std::string& material);
    uint32_t selection_material(const std::string& material) const;  // index into blob_mats_ (UINT32_MAX: none)
    std::vector<terrain::ShadowBlob> scene_blobs_;  // land: shadow_blobs_ + the selection circles of the frame
    render::JamBlobModels jam_models_;  // R5 sensor jamming radius blobs (one model per material + colour)
    std::shared_ptr<const render::BeamStyleTable> beam_styles_ = std::make_shared<render::BeamStyleTable>();
    render::BeamBoneFn beam_bone_;        // bone world positions (HP_trac_bone, hardpoint / muzzle bones)
    bool beams_on_ = false;               // the renderer's beam pass is initialised for this battle
    render::LaserConstants laser_k_;      // GameConstants Laser_Beam / Kite_Z_Scale_Factor
    uint64_t last_tick_ = 0;
    struct ReinforceOverlayState {
        render::FogSyncKey sync;
        render::ReinforceMaskCache mask;
        void reset() { sync.reset(); mask.reset(); }
    } reinforce_overlay_;
    BattleCaptureInput make_capture_input(bool capture_full_hud = false) const;
    void record_capture_stats(const BattleCaptureOutput& res);

    uint32_t pending_ticks_ = 0;
    bool captured_any_ = false;
    BattleViewStats stats_;
};

}  // namespace alamo::game
