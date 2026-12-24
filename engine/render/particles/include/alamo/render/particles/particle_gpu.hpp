// alamo_render_particles - GPU simulation and drawing of the ParticleWorld (R4, Gabriel's decision: particles on the GPU).
//
// Renderer::SceneHook implementation:
//   prepare(): replays the world's queued UpdatePackets on the primary (range clears, then per packet CSUpdate over every
//     slot of its emitters and CSSpawn over its spawn records), builds the frame's draw list (visible systems, parent
//     fade > 0.01, whole-system AABB vs frustum, B.5) and orders each drawn emitter's live particles, back-to-front for
//     sorted emitters (blend 0/2/5/11 with 0x2B; CSSort), in slot order for the others (CSCompact): one dispatch each, a
//     group per emitter, which also writes the emitter's indirect draw (#1957);
//   draw(bucket): systems back-to-front (per renderable, legacy docs/re/RENDER.md 1.4), inside a system its emitters in file order, one
//     indirect draw each (6 vertices x live particles): bucket 8 (Transparent), bucket 7 (Water) for
//     systems flagged water, bucket 11 (Heat) for heat emitters (0x3B, drawn as PrimAlpha); #733 systems with a
//     SystemState::layer draw in that scene's pass instead (has_layer, before the main scene).
// Blend states (SPEC 3.1): 0 opaque (z-write), 1/4 ONE/ONE (alpha fades RGB), 2/5/7/13 SRCALPHA/INVSRCALPHA,
// 3/6 ZERO/SRCCOLOR, 11 the lit bump draw (PrimParticleBumpAlpha, particle_bump.hpp: SRCALPHA/INVSRCALPHA, z-write,
// alpha test; the emitter's 0x45 normal map, light 0 + SH fill from scene_lighting). Scene fog is applied
// (particles.hlsl PSMain, FOG_VALS; [port] the Prim* effects' fog state is untraced). Not reproduced (open item): soft
// depth sprites (4/5/6).
// GPU particle buffers persist across frames; per-frame data goes through the frame ring (alloc_storage / uniform).
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "alamo/assets/texture.hpp"
#include "alamo/render/particles/particle_bump.hpp"
#include "alamo/render/particles/particle_sim.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/render/wind_disturbance.hpp"
#include "alamo/rhi/rhi.hpp"

namespace alamo::jobs {
class JobSystem;
}

namespace alamo::render::particles {

// Colour texture by (directory-less, upper-case) name; null = missing (the built-in soft dot is used).
using ParticleTextureSource = std::function<std::shared_ptr<const assets::TextureAsset>(std::string_view name)>;

// #1894 <dir>\alamo_particles_<vendor>_<device>.vkcache: the VkPipelineCache of the particle renderer (compute and draw
// pipelines), beside the renderer's (render::default_pipeline_cache_dir()); its own file so pipeline_stats() counts particle
// pipelines only.
std::filesystem::path particle_pipeline_cache_path(const std::filesystem::path& dir, const rhi::DeviceCaps& caps);

struct ParticleFrameStats {
    uint32_t packets = 0, updates = 0, spawns = 0, update_groups = 0;
    uint32_t systems = 0, systems_drawn = 0, systems_culled = 0, systems_hidden = 0;
    uint32_t emitters_drawn = 0, draw_calls = 0, sorted_emitters = 0;
    uint32_t sort_dispatches = 0, compact_dispatches = 0;  // #1957 at most one each per frame
    uint32_t water_draws = 0, transparent_draws = 0, heat_draws = 0;
    uint32_t midground_draws = 0, midforeground_draws = 0;  // #733 the SceneLayer passes
    uint32_t textures = 0, textures_pending = 0;
    uint32_t bump_emitters = 0;  // emitters drawn with the blend mode 11 bump draw
    uint32_t reactive_draws = 0;  // #1374 draws into the TAA / FSR / XeSS reactive mask (draw_reactive)
};

class ParticleRenderer final : public SceneHook {
public:
    ParticleRenderer();
    ~ParticleRenderer() override;
    ParticleRenderer(const ParticleRenderer&) = delete;
    ParticleRenderer& operator=(const ParticleRenderer&) = delete;

    // `world` must outlive the renderer; its packets are recorded from now on (set_record_packets). #1894 `pipeline_cache_dir`
    // (hosts pass Renderer::pipeline_cache_dir()): the pipeline cache is loaded from particle_pipeline_cache_path() there and
    // saved at shutdown(); empty: in memory only.
    bool init(rhi::Context& ctx, rhi::Allocator& alloc, rhi::Uploader& up, ParticleWorld& world, ParticleTextureSource textures,
              const std::filesystem::path& pipeline_cache_dir = {});
    // Optional job system for warming pipelines, decoding textures and submitting uploads.
    void set_job_system(jobs::JobSystem* js);
    void shutdown();  // the GPU must be idle
    bool initialized() const { return ctx_ != nullptr; }

    // Scene wind for the Affected_By_Wind particle path (FrameConstants::wind, particles.hlsl: velocity += wind x 0.5 x dt;
    // weather particles step with velocity + 5 x wind). World space, world units per second. Hosts set it at map load
    // from render::scene_wind (map_scene.hpp): land = the active environment's wind, space = zero.
    void set_wind(const Float3& w) { wind_ = w; }
    // #733 the frame's wind disturbance records (render::wind_disturbances, wind_disturbance.hpp): emitters with 0x31 and
    // 0x44 add their push to each particle's step velocity (particles.hlsl CSUpdate). Kept until the next call; an empty
    // span clears them.
    void set_wind_disturbances(std::span<const WindDisturbance> list) { disturbances_.assign(list.begin(), list.end()); }
    // vis1 t05 (ANIM_PARTICLES B.4, legacy docs/re/WEATHER_VISUALS.md §7): the land terrain for the ground behaviour of emitters
    // with 0x2F = 1 / 2 - the height grid (row-major, `width` x `height` vertices `spacing` world units apart from the
    // origin, world z), sampled like terrain::Terrain::sample_height. Empty = no terrain (space): no ground test. Call
    // after init(), with the GPU idle or before the first prepare() that uses it (the buffer is replaced at once).
    bool set_terrain(std::span<const float> heights, uint32_t width, uint32_t height, float spacing);
    // Scene fog on the main-scene particle draws (the renderer forwards its lighting's FOG_VALS before prepare; never in
    // the heat pass).
    void scene_fog(bool enabled, const Float3& color, float fog_x, float fog_y) override {
        fog_on_ = enabled;
        fog_color_ = color;
        fog_x_ = fog_x;
        fog_y_ = fog_y;
    }
    // Light 0 and the fill SH of the frame for the blend mode 11 draw (the renderer forwards its Lighting before prepare).
    void scene_lighting(const Lighting& l) override { light_ = bump_light(l); }
    // Blend mode 11: the specular variant (technique t2, bump_spec_ps; the default, the effect's best technique) or the
    // diffuse one (t1, bump_ps).
    void set_bump_specular(bool on) { bump_specular_ = on; }
    void set_enabled(bool on) { enabled_ = on; }  // global "particles enabled" (B.5); off: nothing drawn (still simulated)
    // Back-to-front sort range (camera distance mapped to 19 bits).
    void set_sort_range(float r) { sort_range_ = r; }
    bool sort_supported() const { return sort_ok_; }

    bool warm_pipelines(const SceneHookPass& pass, bool reactive) override;
    void prepare(rhi::Frame& frame, VkCommandBuffer cmd, const ViewMatrices& view) override;
    bool has(PhaseBucket bucket) const override;
    bool has_layer(SceneLayer layer) const override;  // #733 systems with SystemState::layer
    void draw(const SceneHookPass& pass) override;
    // Bucket 8 interleave by distance with the transparent meshes (B.5): systems of the Transparent list.
    uint32_t draw_count(PhaseBucket bucket) const override;
    float draw_distance(PhaseBucket bucket, uint32_t index) const override;
    void draw_range(const SceneHookPass& pass, uint32_t begin, uint32_t end) override;
    // #1374 the reactive mask: the Water / Transparent lists' reactive emitters (particle_reactive) once more with the
    // PSReactive shader, MAX-blended into the R8 mask, depth-tested, no depth write. Heat and the #733 layer scenes are
    // left out (other targets / depth). Off (set_enabled(false)): nothing.
    uint32_t draw_reactive(const SceneHookPass& pass) override;

    rhi::PipelineCacheStats pipeline_stats() const { return cache_.stats(); }
    bool pipeline_cache_loaded() const { return cache_.loaded_from_disk(); }  // #1894 init found a usable saved cache
    const ParticleFrameStats& last_stats() const { return stats_; }
    // #1957 what the GPU wrote for the last prepare() (tests copy them back): one VkDrawIndirectCommand per drawn emitter,
    // in ParticleWorld::for_each / file order, and per emitter, from its base on, the slots its instances draw.
    const rhi::Buffer& draw_args() const { return draw_args_; }
    const rhi::Buffer& draw_order() const { return order_; }

private:
    struct GpuTexture {
        rhi::Image image;
        rhi::UploadTicket ticket;
        uint32_t id = 0;
        bool ok = false;
        bool ready = false;
        bool loading = false;
    };
    struct DrawItem {
        uint32_t entry = 0;      // draw table index
        uint32_t mode = 2;       // kDraw*: 0 opaque, 1 additive, 2 alpha, 3 modulate, 4 bump
        const GpuTexture* tex = nullptr;
        const GpuTexture* bump = nullptr;  // mode 4: the normal map; otherwise the flat built-in (never sampled)
        bool reactive = false;   // #1374 drawn into the reactive mask too (particle_reactive)
    };
    struct SystemDraw {
        float distance = 0;
        uint32_t first_item = 0;
        uint32_t item_count = 0;
    };
    struct Scratch;
    // `fallback` (null = the soft dot) when the name is empty, missing or still uploading.
    // `*permanent` (if non-null) is set true once the returned pointer will not change on later frames.
    const GpuTexture* texture(const std::string& name, const GpuTexture* fallback = nullptr, bool* permanent = nullptr);
    void upload_texture(GpuTexture& g, const std::string& name, const std::shared_ptr<const assets::TextureAsset>& t);
    VkPipeline pipeline(uint32_t mode, const SceneHookPass& p, bool reactive = false);
    VkDescriptorSet texture_set(rhi::Frame& frame, const GpuTexture* t, const GpuTexture* bump);
    bool create_layouts();

    rhi::Context* ctx_ = nullptr;
    rhi::Allocator* alloc_ = nullptr;
    rhi::Uploader* up_ = nullptr;
    ParticleWorld* world_ = nullptr;
    ParticleTextureSource source_;
    rhi::PipelineCache cache_;
    rhi::SamplerCache samplers_;
    VkDescriptorSetLayout set0_ = VK_NULL_HANDLE, set1_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline cs_update_ = VK_NULL_HANDLE, cs_spawn_ = VK_NULL_HANDLE, cs_sort_ = VK_NULL_HANDLE, cs_clear_ = VK_NULL_HANDLE,
               cs_compact_ = VK_NULL_HANDLE;
    rhi::Buffer particles_, order_, death_;
    rhi::Buffer draw_args_;  // binding 10: a VkDrawIndirectCommand per draw table entry
    rhi::Buffer heights_;  // terrain heights (binding 8; a 16-byte dummy without terrain)
    float ground_[4] = {0, 0, 1, 0};  // grid width, height, spacing, enabled
    uint32_t capacity_ = 0;
    GpuTexture default_tex_;
    GpuTexture flat_bump_;  // missing mode 11 normal maps: n = (0, 0, 1), gloss 0
    BumpLight light_;
    bool bump_specular_ = true;
    std::unordered_map<std::string, std::unique_ptr<GpuTexture>> textures_;
    bool sort_ok_ = false;
    bool enabled_ = true;
    Float3 wind_{0, 0, 0};
    std::vector<WindDisturbance> disturbances_;
    std::vector<Aabb> draw_bounds_;  // prepare: ParticleWorld::draw_bounds (kept between frames)
    bool fog_on_ = false;
    Float3 fog_color_{1, 1, 1};
    float fog_x_ = -0.0002f, fog_y_ = 3.0f;
    float sort_range_ = 20000.0f;
    // Frame state (prepare -> draw).
    rhi::Frame* frame_ = nullptr;
    VkDescriptorSet draw_set_ = VK_NULL_HANDLE;
    std::vector<SystemDraw> lists_[5];  // water, transparent, heat, midground, midforeground (#733: non-heat emitters)
    std::unique_ptr<Scratch> scratch_;  // per-frame reused buffers and O(1) caches (zero steady-state heap churn)
    ParticleFrameStats stats_;
};

}  // namespace alamo::render::particles
