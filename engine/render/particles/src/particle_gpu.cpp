#include "alamo/render/particles/particle_gpu.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_map>

#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"
#include "alamo/render/stream_trace.hpp"
#include "alamo/render/convert.hpp"
#include "alamo/render/frustum.hpp"
#include "alamo/render/particles/particle_bump.hpp"
#include "alamo/render/particles/particle_kite.hpp"
#include "particles_cs_clear.h"
#include "particles_cs_compact.h"
#include "particles_cs_sort.h"
#include "particles_cs_spawn.h"
#include "particles_cs_update.h"
#include "particles_ps.h"
#include "particles_ps_reactive.h"
#include "particles_vs.h"

namespace alamo::render::particles {

namespace {

// GPU records (particles.hlsl; every member 16-byte aligned, so std430 = the C++ layout).
struct ParticleGpu {
    float v[20];  // pos_age, vel_life, rnd, misc, ext (#1375: x the spawn scale 1 + r)
};
static_assert(sizeof(ParticleGpu) == 80);
struct ShapeGpu {
    uint32_t kind[4];
    float a[4], b[4], c[4], d[4];
};
struct DescGpu {
    float accel[4];
    float motion[4];
    uint32_t flags[4];
    float rcolor[4];
    float rot[4];
    float weather[4];
    ShapeGpu vel, pos;
    uint32_t interp[8];
    float tracks[kTrackCount * kTrackSamples];
};
static_assert(sizeof(DescGpu) == 1184);
struct EmitterGpu {
    uint32_t info[4];
    int32_t link[4];
    float prev[12];
    float cur[12];
    float vel_d[4];
    float color[4];  // draw: system colour multiplier (ParticleWorld scalar index 4); update: 1, or line radius, length, fraction under kELineShape (#1215)
};
static_assert(sizeof(EmitterGpu) == 160);
struct FrameConsts {
    float view_proj[16];
    float right[4], up[4], fwd[4], eye[4], wind[4];
    uint32_t counts[4];  // x spawns, y groups, z wind disturbance records (#733)
    float fog_color[4];  // scene fog (set_scene_fog)
    float fog_vals[4];   // FOG_VALS x, y
    float ground[4];     // terrain grid width, height, spacing, enabled (1 / 0)
    float light0_vec[4], light0_dif[4], light0_spec[4];  // blend mode 11 (particle_bump.hpp)
    float sph_fill[12][4];
};
static_assert(sizeof(FrameConsts) == 448);
struct Push {
    uint32_t emitter = 0, mode = 0, fog = 0, flags = 0;  // flags bit 0: the bump draw's specular
};

enum : uint32_t {
    kFObjectSpace = 1u, kFObjectSpaceAccel = 2u, kFWind = 4u, kFRotationFixed = 8u, kFRandomDirection = 16u,
    kFColorUniform = 32u, kFWeather = 64u, kFTail = 128u, kFAdditiveFade = 256u, kFTriangle = 512u,
    kFGroundKill = 1024u, kFGroundBounce = 2048u,  // ground behaviour 1 / 2
    kFWindDisturbance = 4096u,                     // #733 0x31 and 0x44 (0x1676a0 tests both)
    kFGroundAligned = 8192u,                       // #1328 0x2E
};
enum : uint32_t { kEParent = 1u, kELineShape = 8u };

// Draw table entries of a frame: draw_args_'s size, and the compact / sort dispatch's group count (every device allows 65535).
constexpr uint32_t kMaxDrawEntries = 65535;
static_assert(kPoolCap <= 8192);  // particles.hlsl kMaxSlots: the slots of an emitter CSCompact / CSSort order

ShapeGpu shape_gpu(const Shape& s) {
    ShapeGpu g{};
    g.kind[0] = s.kind;
    g.kind[1] = s.sphere_surface ? 1u : 0u;
    g.kind[2] = s.cylinder_surface ? 1u : 0u;
    for (int i = 0; i < 3; ++i) {
        g.a[i] = s.box_min[i];
        g.b[i] = s.box_max[i];
        g.c[i] = s.point[i];
    }
    g.a[3] = s.cube_half;
    g.b[3] = s.sphere_radius;
    g.c[3] = s.cylinder_radius;
    g.d[0] = s.cylinder_height;
    if (s.kind == 5u) g.c[0] = 1.0f;  // #1215: the runtime shape's fraction (+0x34) is 1 unless overridden (0x1619b0 [H])
    return g;
}

DescGpu desc_gpu(const EmitterDef& e) {
    DescGpu d{};
    for (int i = 0; i < 3; ++i) d.accel[i] = e.weather ? 0.0f : e.acceleration[i];
    d.accel[3] = e.weather ? 0.0f : e.gravity;
    d.motion[0] = e.outward_speed;
    d.motion[1] = e.weather ? 0.0f : e.outward_acceleration;
    d.motion[2] = e.inherit_velocity ? e.inherit_velocity_factor : 0.0f;
    d.motion[3] = e.tail_size;
    uint32_t f = 0;
    if (e.object_space) f |= kFObjectSpace;
    if (e.object_space_acceleration) f |= kFObjectSpaceAccel;
    if (e.affected_by_wind) f |= kFWind;
    if (e.affected_by_wind && e.affected_by_wind_disturbance) f |= kFWindDisturbance;
    if (e.rotation_fixed_at_spawn) f |= kFRotationFixed;
    if (e.random_rotation_direction) f |= kFRandomDirection;
    if (e.random_color_uniform) f |= kFColorUniform;
    if (e.weather) f |= kFWeather;
    if (e.has_tail) f |= kFTail;
    if (e.blend_mode == 1 || e.blend_mode == 4) f |= kFAdditiveFade;
    if (e.geometry == 0) f |= kFTriangle;
    if (e.ground_aligned) f |= kFGroundAligned;
    if (!e.weather && e.ground_behavior == 1) f |= kFGroundKill;  // weather particles ignore the ground (SPEC 0x3D)
    if (!e.weather && e.ground_behavior == 2) f |= kFGroundBounce;
    d.flags[0] = f;
    d.flags[1] = e.blend_mode;
    d.flags[2] = std::max<uint32_t>(e.texture_cells, 1u);
    d.flags[3] = std::max<uint32_t>(static_cast<uint32_t>(std::lround(std::sqrt(static_cast<double>(d.flags[2])))), 1u);
    for (int i = 0; i < 4; ++i) d.rcolor[i] = e.random_color[i];
    d.rot[0] = e.random_scale;
    d.rot[1] = e.random_rotation_speed;
    d.rot[2] = e.weather_cube_size;
    d.rot[3] = e.weather_camera_distance;
    d.weather[0] = e.weather_fade_start;
    d.weather[1] = e.weather_fade_length;
    d.weather[2] = e.bounciness;  // vis1 t05
    d.weather[3] = tail_bound(e);  // #1375: the tail's D (particle_kite.hpp)
    d.vel = shape_gpu(e.velocity);
    d.pos = shape_gpu(e.position);
    for (uint32_t t = 0; t < kTrackCount; ++t) {
        d.interp[t] = e.tracks[t].interpolation;
        for (uint32_t i = 0; i < kTrackSamples; ++i) d.tracks[t * kTrackSamples + i] = e.tracks[t].v[i];
    }
    return d;
}

void rows(const Mat3x4& m, float (&out)[12]) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) out[r * 4 + c] = m.m[r][c];
}

VkDescriptorBufferInfo range_of(const rhi::UniformAlloc& a) { return {a.buffer, a.offset, a.size}; }

}  // namespace

struct ParticleRenderer::Scratch {
    struct Pending {
        uint32_t bucket = 0;
        float distance = 0.0f;
        uint32_t first_item = 0;
        uint32_t item_count = 0;
    };
    struct PipeKey {
        VkFormat color = VK_FORMAT_UNDEFINED;
        VkFormat depth = VK_FORMAT_UNDEFINED;
        VkFormat stencil = VK_FORMAT_UNDEFINED;
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
        bool reactive = false;
        bool operator==(const PipeKey& o) const = default;
    };
    struct PipeSlot {
        PipeKey key{};
        VkPipeline pipes[kDrawBump + 1] = {};
        bool attempted[kDrawBump + 1] = {};
        bool warming_started = false;
        jobs::JobCounter compiling;

        VkPipeline get(ParticleRenderer& renderer, uint32_t mode);
    };
    struct DescRef {
        const EmitterDef* def = nullptr;
        const DescGpu* cached = nullptr;
    };
    struct SystemCache {
        std::weak_ptr<const SystemDef> alive;
        std::vector<DescGpu> descs;
        std::vector<const GpuTexture*> color_tex;
        std::vector<const GpuTexture*> bump_tex;
    };
    jobs::JobSystem* js = nullptr;
    std::atomic<uint64_t> generation_{1};
    std::atomic<uint64_t> stale_completions_rejected_{0};
    std::mutex tex_mutex;
    jobs::JobCounter tex_inflight;
    std::vector<GpuTexture*> tex_ready;
    std::unordered_map<const SystemDef*, SystemCache> sys_cache;
    std::unordered_map<const EmitterDef*, uint32_t> desc_index;
    std::vector<DescRef> desc_list;
    std::vector<EmitterGpu> draw_table;
    std::vector<DrawItem> draw_items;
    std::vector<DrawItem> sys_main, sys_heat;
    std::vector<Pending> pend;
    std::vector<uint32_t> compact_entries, sort_entries;  // draw table entries, unsorted / sorted emitters
    std::vector<float> wind_records;
    std::vector<EmitterGpu> ems;
    std::vector<uint32_t> groups;
    uint32_t next_tex_id = 1;  // 0 reserved for default_tex_
    std::vector<VkDescriptorSet> flat_tex_sets;  // O(1) by GpuTexture::id when bump == &flat_bump_
    std::vector<std::pair<std::pair<const GpuTexture*, const GpuTexture*>, VkDescriptorSet>> bump_tex_sets;
    std::deque<PipeSlot> pipe_slots;  // a warm-up job keeps its slot while other attachment formats are added

    PipeSlot& slot(const SceneHookPass& pass, bool reactive) {
        const PipeKey key{pass.color_format, pass.depth_format, pass.stencil_format, pass.samples, reactive};
        for (PipeSlot& s : pipe_slots)
            if (s.key == key) return s;
        PipeSlot& s = pipe_slots.emplace_back();
        s.key = key;
        return s;
    }
};

ParticleRenderer::ParticleRenderer() : scratch_(std::make_unique<Scratch>()) {}
ParticleRenderer::~ParticleRenderer() { shutdown(); }

bool ParticleRenderer::create_layouts() {
    const rhi::DeviceFns& fn = ctx_->vkd();
    const VkShaderStageFlags all = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    std::array<VkDescriptorSetLayoutBinding, 11> b0{};
    for (uint32_t i = 0; i < b0.size(); ++i) {
        b0[i].binding = i;
        b0[i].descriptorType = i == 7 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b0[i].descriptorCount = 1;
        b0[i].stageFlags = all;
    }
    auto ci = rhi::vk_struct<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    ci.bindingCount = static_cast<uint32_t>(b0.size());
    ci.pBindings = b0.data();
    if (fn.vkCreateDescriptorSetLayout(ctx_->device(), &ci, nullptr, &set0_) != VK_SUCCESS) return false;
    std::array<VkDescriptorSetLayoutBinding, 2> b1{};  // colour texture, bump texture (mode 4)
    for (uint32_t i = 0; i < 2; ++i) {
        b1[i].binding = i;
        b1[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b1[i].descriptorCount = 1;
        b1[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    ci.bindingCount = static_cast<uint32_t>(b1.size());
    ci.pBindings = b1.data();
    if (fn.vkCreateDescriptorSetLayout(ctx_->device(), &ci, nullptr, &set1_) != VK_SUCCESS) return false;
    const VkDescriptorSetLayout sets[2] = {set0_, set1_};
    layout_ = rhi::create_pipeline_layout(*ctx_, sets, sizeof(Push), all);
    return layout_ != VK_NULL_HANDLE;
}

std::filesystem::path particle_pipeline_cache_path(const std::filesystem::path& dir, const rhi::DeviceCaps& caps) {
    char name[64];
    std::snprintf(name, sizeof name, "alamo_particles_%04x_%04x.vkcache", caps.vendor_id, caps.device_id);
    return alamo::long_path(dir / name);  // \\?\ on Windows, as render::builtin_pipeline_cache_path()
}

bool ParticleRenderer::init(rhi::Context& ctx, rhi::Allocator& alloc, rhi::Uploader& up, ParticleWorld& world,
                            ParticleTextureSource textures, const std::filesystem::path& pipeline_cache_dir) {
    shutdown();
    ctx_ = &ctx;
    alloc_ = &alloc;
    up_ = &up;
    world_ = &world;
    source_ = std::move(textures);
    capacity_ = world.gpu_capacity();
    samplers_.init(ctx);
    const std::filesystem::path cache_file =
        pipeline_cache_dir.empty() ? std::filesystem::path() : particle_pipeline_cache_path(pipeline_cache_dir, ctx.caps());
    if (!cache_.init(ctx, cache_file) || !create_layouts()) {
        log::errorf("particles", "pipeline layout creation failed");
        shutdown();
        return false;
    }
    auto compute = [&](std::span<const unsigned char> code, const char* entry, const char* name) {
        const std::vector<uint32_t> spv = rhi::spirv_from_bytes(std::span<const uint8_t>(code.data(), code.size()));
        rhi::ComputePipelineDesc d;
        d.cs_spirv = spv;
        d.entry = entry;
        d.layout = layout_;
        d.name = name;
        return cache_.create_compute(d);
    };
    cs_update_ = compute(g_particles_cs_update, "CSUpdate", "particles.update");
    cs_spawn_ = compute(g_particles_cs_spawn, "CSSpawn", "particles.spawn");
    cs_clear_ = compute(g_particles_cs_clear, "CSClear", "particles.clear");
    cs_compact_ = compute(g_particles_cs_compact, "CSCompact", "particles.compact");
    // CSSort: 256 threads, 32 KiB of group-shared keys.
    VkPhysicalDeviceProperties props{};
    ctx.vki().vkGetPhysicalDeviceProperties(ctx.physical_device(), &props);
    sort_ok_ = props.limits.maxComputeSharedMemorySize >= 32768 && props.limits.maxComputeWorkGroupInvocations >= 256 &&
               props.limits.maxComputeWorkGroupSize[0] >= 256;
    if (sort_ok_) cs_sort_ = compute(g_particles_cs_sort, "CSSort", "particles.sort");
    sort_ok_ = sort_ok_ && cs_sort_ != VK_NULL_HANDLE;
    if (!cs_update_ || !cs_spawn_ || !cs_clear_ || !cs_compact_) {
        log::errorf("particles", "compute pipeline creation failed");
        shutdown();
        return false;
    }
    const VkBufferUsageFlags su = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!alloc.create_buffer(static_cast<VkDeviceSize>(capacity_) * sizeof(ParticleGpu), su, rhi::MemoryUsage::GpuOnly, particles_,
                             "particles.pool") ||
        !alloc.create_buffer(static_cast<VkDeviceSize>(capacity_) * 4, su | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, rhi::MemoryUsage::GpuOnly,
                             order_, "particles.order") ||
        !alloc.create_buffer(kMaxDrawEntries * sizeof(VkDrawIndirectCommand),
                             su | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, rhi::MemoryUsage::GpuOnly,
                             draw_args_, "particles.draw_args") ||
        !alloc.create_buffer(static_cast<VkDeviceSize>(capacity_) * 16, su, rhi::MemoryUsage::GpuOnly, death_, "particles.death") ||
        !alloc.create_buffer(16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, rhi::MemoryUsage::Dynamic, heights_, "particles.heights")) {
        log::errorf("particles", "particle buffers (%u particles) failed", capacity_);
        shutdown();
        return false;
    }
    // Built-in textures: the soft dot (missing / fallback colour textures, 64x64 white, alpha = radial falloff) and a flat
    // normal map (missing bump textures of mode 11: n = (0, 0, 1), gloss 0).
    auto builtin = [&](GpuTexture& g, uint32_t size, const char* name, auto texel) {
        std::vector<uint8_t> data(static_cast<size_t>(size) * size * 4);
        for (uint32_t y = 0; y < size; ++y)
            for (uint32_t x = 0; x < size; ++x) texel(x, y, &data[(static_cast<size_t>(y) * size + x) * 4]);
        rhi::ImageDesc d;
        d.format = rhi::Format::RGBA8;
        d.width = d.height = size;
        d.mips = 1;
        d.name = name;
        if (!alloc.create_image(d, g.image)) return false;
        const rhi::SubresourceData sub{0, 0, std::span<const uint8_t>(data)};
        g.ticket = up.upload_image(g.image, std::span<const rhi::SubresourceData>(&sub, 1));
        g.ok = static_cast<bool>(g.ticket);
        if (g.ok) g.ok = up.finish(g.ticket);
        return g.ok;  // every set-1 descriptor samples both built-ins: init fails without them
    };
    const bool dot_ok = builtin(default_tex_, 64, "particles.dot", [](uint32_t x, uint32_t y, uint8_t* p) {
        const float dx = (static_cast<float>(x) + 0.5f) / 32.0f - 1.0f, dy = (static_cast<float>(y) + 0.5f) / 32.0f - 1.0f;
        const float a = std::clamp(1.0f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
        p[0] = p[1] = p[2] = 255;
        p[3] = static_cast<uint8_t>(std::lround(a * a * 255.0f));
    });
    const bool flat_ok = dot_ok && builtin(flat_bump_, 4, "particles.flat_bump", [](uint32_t, uint32_t, uint8_t* p) {
        p[0] = p[1] = 128;
        p[2] = 255;
        p[3] = 0;
    });
    if (!flat_ok) {
        shutdown();
        return false;
    }
    world.set_record_packets(true);
    // Every range allocated before init must be cleared on the GPU before its first use.
    return true;
}

void ParticleRenderer::set_job_system(jobs::JobSystem* js) {
    if (!scratch_) return;
    if (scratch_->js) {
        if (!scratch_->tex_inflight.done()) StreamTrace::wait(StreamKind::Texture, *scratch_->js, scratch_->tex_inflight);
        for (auto& slot : scratch_->pipe_slots)
            if (!slot.compiling.done()) StreamTrace::wait(StreamKind::Pipeline, *scratch_->js, slot.compiling);
    }
    scratch_->js = js;
}

void ParticleRenderer::shutdown() {
    if (scratch_) scratch_->generation_.fetch_add(1, std::memory_order_acq_rel);
    set_job_system(nullptr);
    if (!ctx_) return;
    const rhi::DeviceFns& fn = ctx_->vkd();
    const VkDevice dev = ctx_->device();
    for (const auto& slot : scratch_->pipe_slots)
        for (VkPipeline p : slot.pipes)
            if (p) fn.vkDestroyPipeline(dev, p, nullptr);
    for (VkPipeline* p : {&cs_update_, &cs_spawn_, &cs_sort_, &cs_clear_, &cs_compact_}) {
        if (*p) fn.vkDestroyPipeline(dev, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    if (layout_) fn.vkDestroyPipelineLayout(dev, layout_, nullptr);
    if (set0_) fn.vkDestroyDescriptorSetLayout(dev, set0_, nullptr);
    if (set1_) fn.vkDestroyDescriptorSetLayout(dev, set1_, nullptr);
    layout_ = VK_NULL_HANDLE;
    set0_ = set1_ = VK_NULL_HANDLE;
    for (auto& [n, t] : textures_)
        if (t->image) {
            up_->forget(t->image.handle);
            alloc_->destroy(t->image);
        }
    textures_.clear();
    if (default_tex_.image) {
        up_->forget(default_tex_.image.handle);
        alloc_->destroy(default_tex_.image);
    }
    default_tex_ = GpuTexture{};
    if (flat_bump_.image) {
        up_->forget(flat_bump_.image.handle);
        alloc_->destroy(flat_bump_.image);
    }
    flat_bump_ = GpuTexture{};
    for (rhi::Buffer* b : {&particles_, &order_, &death_, &heights_, &draw_args_})
        if (*b) alloc_->destroy(*b);
    ground_[3] = 0.0f;
    cache_.shutdown(true);  // saves it when init was given a pipeline_cache_dir (draw pipeline jobs waited above)
    samplers_.shutdown();
    if (world_) world_->set_record_packets(false);
    for (auto& l : lists_) l.clear();
    if (scratch_) {
        scratch_->tex_ready.clear();
        scratch_->sys_cache.clear();
        scratch_->desc_index.clear();
        scratch_->desc_list.clear();
        scratch_->draw_table.clear();
        scratch_->draw_items.clear();
        scratch_->sys_main.clear();
        scratch_->sys_heat.clear();
        scratch_->pend.clear();
        scratch_->compact_entries.clear();
        scratch_->sort_entries.clear();
        scratch_->wind_records.clear();
        scratch_->ems.clear();
        scratch_->groups.clear();
        scratch_->flat_tex_sets.clear();
        scratch_->bump_tex_sets.clear();
        scratch_->pipe_slots.clear();
        scratch_->next_tex_id = 1;
    }
    ctx_ = nullptr;
    world_ = nullptr;
}

bool ParticleRenderer::set_terrain(std::span<const float> heights, uint32_t width, uint32_t height, float spacing) {
    if (!alloc_) return false;
    ground_[3] = 0.0f;
    const bool ok_grid = width >= 2 && height >= 2 && spacing > 0.0f && heights.size() >= static_cast<size_t>(width) * height;
    const VkDeviceSize bytes = ok_grid ? static_cast<VkDeviceSize>(heights.size_bytes()) : 16;
    rhi::Buffer b;
    if (!alloc_->create_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, rhi::MemoryUsage::Dynamic, b, "particles.heights") || !b.mapped()) {
        if (b) alloc_->destroy(b);
        return false;
    }
    if (ok_grid) std::memcpy(b.mapped(), heights.data(), heights.size_bytes());
    if (heights_) alloc_->destroy(heights_);
    heights_ = std::move(b);
    if (!ok_grid) return heights.empty();
    ground_[0] = static_cast<float>(width);
    ground_[1] = static_cast<float>(height);
    ground_[2] = spacing;
    ground_[3] = 1.0f;
    return true;
}

void ParticleRenderer::upload_texture(GpuTexture& g, const std::string& name, const std::shared_ptr<const assets::TextureAsset>& t) {
    rhi::Swizzle sw = rhi::Swizzle::Identity;
    const rhi::Format f = t ? to_rhi_format(t->format) : rhi::Format::Undefined;
    const bool usable = t && !t->is_fallback && f != rhi::Format::Undefined && !t->cubemap && t->layers == 1 && t->mip_levels > 0 &&
                        t->levels.size() == t->mip_levels && to_rhi_swizzle(t->swizzle, sw) &&
                        (!rhi::format_info(f).compressed || ctx_->caps().texture_bc);
    if (usable) {
        rhi::ImageDesc d;
        d.format = f;
        d.width = t->width;
        d.height = t->height;
        d.mips = t->mip_levels;
        d.swizzle = sw;
        d.name = name.c_str();
        if (alloc_->create_image(d, g.image)) {
            std::vector<rhi::SubresourceData> subs;
            subs.reserve(t->levels.size());
            for (const assets::TextureLevel& l : t->levels) subs.push_back({l.mip, l.layer, t->level_bytes(l)});
            g.ticket = up_->upload_image(g.image, subs, rhi::ImageState::ShaderRead);
            g.ok = static_cast<bool>(g.ticket);
        }
    }
    if (!g.ok) log::warnf("particles", "texture %s missing / unusable: built-in texture used", name.c_str());
}

const ParticleRenderer::GpuTexture* ParticleRenderer::texture(const std::string& name, const GpuTexture* fallback, bool* permanent) {
    if (!fallback) fallback = &default_tex_;
    if (name.empty() || !source_) {
        if (permanent) *permanent = true;
        return fallback;
    }
    auto [it, inserted] = textures_.try_emplace(name);
    if (inserted) {
        it->second = std::make_unique<GpuTexture>();
        GpuTexture& g = *it->second;
        g.id = scratch_->next_tex_id++;
        if (scratch_->js && !scratch_->js->serial()) {
            g.loading = true;
            Scratch* sc_ptr = scratch_.get();
            GpuTexture* target = &g;
            ParticleTextureSource src = source_;
            std::string tex_name = name;
            const uint64_t job_gen = sc_ptr->generation_.load(std::memory_order_acquire);
            StreamTrace::queue(StreamKind::Texture, *sc_ptr->js,
                sc_ptr->tex_inflight,
                [this, sc_ptr, target, src = std::move(src), tex_name = std::move(tex_name), job_gen] {
                    if (sc_ptr->generation_.load(std::memory_order_acquire) != job_gen) {
                        sc_ptr->stale_completions_rejected_.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    auto tex_asset = src(tex_name);
                    if (sc_ptr->generation_.load(std::memory_order_acquire) != job_gen) {
                        sc_ptr->stale_completions_rejected_.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    upload_texture(*target, tex_name, tex_asset);
                    if (sc_ptr->generation_.load(std::memory_order_acquire) != job_gen) {
                        sc_ptr->stale_completions_rejected_.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    std::lock_guard<std::mutex> lk(sc_ptr->tex_mutex);
                    sc_ptr->tex_ready.push_back(target);
                });
        } else {
            StreamTrace::synchronous(StreamKind::Texture);
            upload_texture(g, name, source_(name));
        }
    }
    GpuTexture& g = *it->second;
    if (g.loading) {
        ++stats_.textures_pending;
        if (permanent) *permanent = false;
        return fallback;
    }
    if (!g.ok) {
        if (permanent) *permanent = true;
        return fallback;
    }
    if (!g.ready) {
        if (!up_->ready(g.ticket)) {
            ++stats_.textures_pending;
            if (permanent) *permanent = false;
            return fallback;
        }
        g.ready = true;
    }
    if (permanent) *permanent = true;
    return &g;
}

VkDescriptorSet ParticleRenderer::texture_set(rhi::Frame& frame, const GpuTexture* t, const GpuTexture* bump) {
    Scratch& sc = *scratch_;
    const bool flat_bump = bump == &flat_bump_;
    if (flat_bump) {
        if (t->id < sc.flat_tex_sets.size() && sc.flat_tex_sets[t->id] != VK_NULL_HANDLE) return sc.flat_tex_sets[t->id];
    } else {
        const auto key = std::make_pair(t, bump);
        for (const auto& kv : sc.bump_tex_sets)
            if (kv.first == key) return kv.second;
    }
    const VkDescriptorSet s = frame.descriptors(0).allocate(set1_);
    if (s) {
        const VkSampler smp = samplers_.get(rhi::SamplerKey::linear_clamp());
        const VkDescriptorImageInfo ii[2] = {{smp, t->image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                             {smp, bump->image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        VkWriteDescriptorSet w[2];
        for (uint32_t i = 0; i < 2; ++i) {
            w[i] = rhi::vk_struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            w[i].dstSet = s;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[i].pImageInfo = &ii[i];
        }
        ctx_->vkd().vkUpdateDescriptorSets(ctx_->device(), 2, w, 0, nullptr);
    }
    if (flat_bump) {
        if (t->id >= sc.flat_tex_sets.size()) sc.flat_tex_sets.resize(static_cast<size_t>(t->id) + 1u, VK_NULL_HANDLE);
        sc.flat_tex_sets[t->id] = s;
    } else {
        sc.bump_tex_sets.emplace_back(std::make_pair(t, bump), s);
    }
    return s;
}

bool ParticleRenderer::warm_pipelines(const SceneHookPass& pass, bool reactive) {
    auto& slot = scratch_->slot(pass, reactive);
    if (!slot.warming_started) {
        slot.warming_started = true;
        Scratch* sc_ptr = scratch_.get();
        const uint64_t job_gen = sc_ptr->generation_.load(std::memory_order_acquire);
        auto build = [this, sc_ptr, &slot, job_gen] {
            if (sc_ptr->generation_.load(std::memory_order_acquire) != job_gen) {
                sc_ptr->stale_completions_rejected_.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            // The reactive pass shares one blend/depth state. Push still carries the emitter's original mode.
            const uint32_t last = slot.key.reactive ? kDrawOpaque : kDrawBump;
            for (uint32_t mode = 0; mode <= last; ++mode) {
                if (sc_ptr->generation_.load(std::memory_order_acquire) != job_gen) {
                    sc_ptr->stale_completions_rejected_.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                slot.get(*this, mode);
            }
        };
        if (scratch_->js && !scratch_->js->serial()) StreamTrace::queue(StreamKind::Pipeline, *scratch_->js, slot.compiling, build);
        else {
            StreamTrace::synchronous(StreamKind::Pipeline);
            build();
        }
    }
    return slot.compiling.done();
}

VkPipeline ParticleRenderer::pipeline(uint32_t mode, const SceneHookPass& p, bool reactive) {
    auto& slot = scratch_->slot(p, reactive);
    if (!slot.compiling.done()) return VK_NULL_HANDLE;
    return slot.get(*this, reactive ? kDrawOpaque : mode);
}

VkPipeline ParticleRenderer::Scratch::PipeSlot::get(ParticleRenderer& renderer, uint32_t mode) {
    if (mode > kDrawBump) return VK_NULL_HANDLE;
    if (attempted[mode]) return pipes[mode];
    attempted[mode] = true;
    const bool reactive = key.reactive;
    const std::vector<uint32_t> vs = rhi::spirv_from_bytes(std::span<const uint8_t>(g_particles_vs, sizeof g_particles_vs));
    const std::vector<uint32_t> fs =
        reactive ? rhi::spirv_from_bytes(std::span<const uint8_t>(g_particles_ps_reactive, sizeof g_particles_ps_reactive))
                 : rhi::spirv_from_bytes(std::span<const uint8_t>(g_particles_ps, sizeof g_particles_ps));
    rhi::GraphicsPipelineDesc d;
    d.vs_spirv = vs;
    d.fs_spirv = fs;
    d.vs_entry = "VSMain";
    d.fs_entry = reactive ? "PSReactive" : "PSMain";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.depth.depth_test = key.depth != VK_FORMAT_UNDEFINED;
    // Opaque (0) and the bump draw (PrimParticleBumpAlpha t1 / t2: ZWRITEENABLE 1) write depth; the reactive mask never does.
    d.depth.depth_write = !reactive && (mode == kDrawOpaque || mode == kDrawBump) && d.depth.depth_test;
    d.depth.depth_op = VK_COMPARE_OP_LESS_OR_EQUAL;
    switch (reactive ? UINT32_MAX : mode) {
        case 1:  // ONE / ONE
            d.blend.enable = true;
            d.blend.src_color = d.blend.dst_color = VK_BLEND_FACTOR_ONE;
            d.blend.src_alpha = VK_BLEND_FACTOR_ZERO;
            d.blend.dst_alpha = VK_BLEND_FACTOR_ONE;
            break;
        case 2:  // SRCALPHA / INVSRCALPHA
        case 4:  // bump (blend mode 11): SRCALPHA / INVSRCALPHA
            d.blend.enable = true;
            d.blend.src_color = VK_BLEND_FACTOR_SRC_ALPHA;
            d.blend.dst_color = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            d.blend.src_alpha = VK_BLEND_FACTOR_SRC_ALPHA;
            d.blend.dst_alpha = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case 3:  // ZERO / SRCCOLOR
            d.blend.enable = true;
            d.blend.src_color = VK_BLEND_FACTOR_ZERO;
            d.blend.dst_color = VK_BLEND_FACTOR_SRC_COLOR;
            d.blend.src_alpha = VK_BLEND_FACTOR_ZERO;
            d.blend.dst_alpha = VK_BLEND_FACTOR_ONE;
            break;
        default: break;
    }
    if (reactive) {  // #1374 R8 mask: the largest value of the particles over the pixel
        d.blend.enable = true;
        d.blend.src_color = d.blend.dst_color = VK_BLEND_FACTOR_ONE;
        d.blend.color_op = VK_BLEND_OP_MAX;
        d.blend.src_alpha = d.blend.dst_alpha = VK_BLEND_FACTOR_ONE;
        d.blend.alpha_op = VK_BLEND_OP_MAX;
        d.blend.write_mask = VK_COLOR_COMPONENT_R_BIT;
    }
    d.color_formats = std::span<const VkFormat>(&key.color, 1);
    d.depth_format = key.depth;
    d.stencil_format = key.stencil;
    d.samples = key.samples;
    d.layout = renderer.layout_;
    d.name = reactive ? "particles.reactive" : "particles.draw";
    const VkPipeline pl = renderer.cache_.create_graphics(d);
    if (!pl) log::errorf("particles", "draw pipeline (mode %u) failed", mode);
    pipes[mode] = pl;
    return pl;
}

void ParticleRenderer::prepare(rhi::Frame& frame, VkCommandBuffer cmd, const ViewMatrices& view) {
    Scratch& sc = *scratch_;
    for (auto& l : lists_) l.clear();
    sc.flat_tex_sets.assign(sc.next_tex_id, VK_NULL_HANDLE);
    sc.bump_tex_sets.clear();
    draw_set_ = VK_NULL_HANDLE;
    frame_ = &frame;
    stats_ = ParticleFrameStats{};
    if (!ctx_ || !world_) return;
    // Workers own the image and ticket until publication. texture() checks ready() before sampling.
    {
        std::lock_guard<std::mutex> lk(sc.tex_mutex);
        for (GpuTexture* t : sc.tex_ready) t->loading = false;
        sc.tex_ready.clear();
    }
    const rhi::DeviceFns& fn = ctx_->vkd();
    std::vector<UpdatePacket> packets = world_->take_packets();
    stats_.packets = static_cast<uint32_t>(packets.size());

    // Descriptor tables of this frame: one DescGpu per distinct emitter definition.
    auto& desc_index = sc.desc_index;
    auto& desc_list = sc.desc_list;
    desc_index.clear();
    desc_list.clear();
    auto desc_of = [&](const EmitterDef* e, const DescGpu* cached) {
        auto [it, inserted] = desc_index.try_emplace(e, static_cast<uint32_t>(desc_list.size()));
        if (inserted) desc_list.push_back({e, cached});
        else if (cached && !desc_list[it->second].cached) desc_list[it->second].cached = cached;
        return it->second;
    };
    // Camera.
    FrameConsts fc{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) fc.view_proj[r * 4 + c] = view.view_proj.m[r][c];
    for (int c = 0; c < 3; ++c) {
        fc.right[c] = view.view.m[0][c];
        fc.up[c] = view.view.m[1][c];
        fc.fwd[c] = -view.view.m[2][c];
    }
    fc.eye[0] = view.eye.x;
    fc.eye[1] = view.eye.y;
    fc.eye[2] = view.eye.z;
    fc.eye[3] = sort_range_;
    fc.wind[0] = wind_.x;
    fc.wind[1] = wind_.y;
    fc.wind[2] = wind_.z;
    fc.fog_color[0] = fog_color_.x;
    fc.fog_color[1] = fog_color_.y;
    fc.fog_color[2] = fog_color_.z;
    fc.fog_vals[0] = fog_x_;
    fc.fog_vals[1] = fog_y_;
    for (int i = 0; i < 4; ++i) fc.ground[i] = ground_[i];
    fc.counts[2] = static_cast<uint32_t>(disturbances_.size());
    const Float3* lv[3] = {&light_.vector, &light_.diffuse, &light_.specular};
    float* lo[3] = {fc.light0_vec, fc.light0_dif, fc.light0_spec};
    for (int k = 0; k < 3; ++k) {
        lo[k][0] = lv[k]->x;
        lo[k][1] = lv[k]->y;
        lo[k][2] = lv[k]->z;
    }
    for (size_t r = 0; r < light_.sph_fill.size(); ++r) {
        fc.sph_fill[r][0] = light_.sph_fill[r].x;
        fc.sph_fill[r][1] = light_.sph_fill[r].y;
        fc.sph_fill[r][2] = light_.sph_fill[r].z;
        fc.sph_fill[r][3] = light_.sph_fill[r].w;
    }

    // ---- Draw list (B.5): visible systems with parent fade > 0.01, AABB vs frustum, back-to-front.
    auto& draw_table = sc.draw_table;
    auto& draw_items = sc.draw_items;
    auto& pend = sc.pend;
    auto& compact_entries = sc.compact_entries;
    auto& sort_entries = sc.sort_entries;
    draw_table.clear();
    draw_items.clear();
    pend.clear();
    compact_entries.clear();
    sort_entries.clear();
    const Frustum fr = frustum_of(view.view_proj);
    world_->draw_bounds(draw_bounds_);  // every candidate's box, across the workers
    world_->for_each([&](uint32_t index, const SystemState& s) {
        ++stats_.systems;
        if (!enabled_ || !s.visible || !(s.fade > 0.01f)) {
            ++stats_.systems_hidden;
            return;
        }
        const Aabb& box = draw_bounds_[index];  // bounds(s): empty emitters a unit box at the system (B.5)
        // #1061: weather particles draw around the camera, not around the system (at the origin): never culled.
        const bool around_eye = ParticleWorld::camera_relative(s);
        if (!around_eye && !aabb_visible(fr, box)) {
            ++stats_.systems_culled;
            return;
        }
        // Submitted: "drawn" for the invisible-system throttle (+0xC9, B.4) [M: also while it has no live particles].
        world_->mark_drawn(index);
        bool any = false;
        for (const EmitterState& e : s.emitters) any = any || (e.live > 0 && e.base != UINT32_MAX);
        if (!any) return;
        const float cx = 0.5f * (box.min.x + box.max.x) - view.eye.x, cy = 0.5f * (box.min.y + box.max.y) - view.eye.y,
                    cz = 0.5f * (box.min.z + box.max.z) - view.eye.z;
        const float dist = around_eye ? 0.0f : cx * cx + cy * cy + cz * cz;
        // #733 a midground / midforeground system draws in that scene (its heat emitters stay in the heat pass).
        const uint32_t main_list = s.layer == static_cast<uint8_t>(SceneLayer::Midground)       ? 3u
                                   : s.layer == static_cast<uint8_t>(SceneLayer::Midforeground) ? 4u
                                   : s.water                                                    ? 0u
                                                                                                : 1u;
        sc.sys_main.clear();
        sc.sys_heat.clear();
        Scratch::SystemCache* sys_c = nullptr;
        if (s.def) {
            auto& entry = sc.sys_cache[s.def.get()];
            if (entry.alive.expired() || entry.descs.size() != s.def->emitters.size()) {
                entry.alive = s.def;
                const size_t n = s.def->emitters.size();
                entry.descs.resize(n);
                for (size_t i = 0; i < n; ++i) entry.descs[i] = desc_gpu(s.def->emitters[i]);
                entry.color_tex.assign(n, nullptr);
                entry.bump_tex.assign(n, nullptr);
            }
            sys_c = &entry;
        }
        for (const EmitterState& e : s.emitters) {  // file order
            if (e.live == 0 || e.base == UINT32_MAX || !e.def->enabled) continue;
            const size_t ei = e.def->index;
            const bool cached_ok = sys_c && ei < sys_c->descs.size() && e.def == &s.def->emitters[ei];
            EmitterGpu g{};
            g.info[0] = e.base;
            g.info[1] = e.pool;
            g.info[2] = desc_of(e.def, cached_ok ? &sys_c->descs[ei] : nullptr);
            const bool sorted = sort_ok_ && e.def->sorted() && !e.def->heat;
            g.link[0] = -1;
            g.link[1] = static_cast<int32_t>(e.base);
            rows(s.cur, g.prev);
            rows(s.cur, g.cur);
            g.vel_d[3] = std::min(s.fade, 1.0f);
            for (int c = 0; c < 4; ++c) g.color[c] = s.color[c];
            const auto entry = static_cast<uint32_t>(draw_table.size());
            draw_table.push_back(g);
            (sorted ? sort_entries : compact_entries).push_back(entry);
            DrawItem di;
            di.entry = entry;
            di.mode = particle_draw_mode(*e.def);  // heat: PrimAlpha (SPEC 0x3B); 11: the lit bump draw
            if (cached_ok && sys_c->color_tex[ei]) {
                di.tex = sys_c->color_tex[ei];
            } else {
                bool perm = false;
                di.tex = texture(e.def->color_texture, nullptr, &perm);
                if (cached_ok && perm) sys_c->color_tex[ei] = di.tex;
            }
            if (di.mode == kDrawBump) {
                if (cached_ok && sys_c->bump_tex[ei]) {
                    di.bump = sys_c->bump_tex[ei];
                } else {
                    bool perm = false;
                    di.bump = texture(e.def->bump_texture, &flat_bump_, &perm);
                    if (cached_ok && perm) sys_c->bump_tex[ei] = di.bump;
                }
            } else {
                di.bump = &flat_bump_;
            }
            di.reactive = particle_reactive(*e.def);
            if (di.mode == kDrawBump) ++stats_.bump_emitters;
            (e.def->heat ? sc.sys_heat : sc.sys_main).push_back(di);
            ++stats_.emitters_drawn;
        }
        ++stats_.systems_drawn;
        if (!sc.sys_main.empty()) {
            const auto first = static_cast<uint32_t>(draw_items.size());
            draw_items.insert(draw_items.end(), sc.sys_main.begin(), sc.sys_main.end());
            pend.push_back({main_list, dist, first, static_cast<uint32_t>(sc.sys_main.size())});
        }
        if (!sc.sys_heat.empty()) {
            const auto first = static_cast<uint32_t>(draw_items.size());
            draw_items.insert(draw_items.end(), sc.sys_heat.begin(), sc.sys_heat.end());
            pend.push_back({2u, dist, first, static_cast<uint32_t>(sc.sys_heat.size())});
        }
    });
    // Back-to-front per renderable; ties keep creation order (stable).
    std::stable_sort(pend.begin(), pend.end(), [](const Scratch::Pending& a, const Scratch::Pending& b) { return a.distance > b.distance; });
    for (const Scratch::Pending& p : pend) lists_[p.bucket].push_back(SystemDraw{p.distance, p.first_item, p.item_count});
    // Packets reference descriptors too.
    for (const UpdatePacket& p : packets)
        for (const PacketEmitter& e : p.emitters) (void)desc_of(e.def, nullptr);

    if (desc_list.empty() && packets.empty()) return;
    // ---- Upload the descriptor table.
    const rhi::UniformAlloc da = frame.alloc_storage(std::max<size_t>(desc_list.size(), 1) * sizeof(DescGpu));
    if (!da) {
        log::errorf("particles", "frame ring full (descriptors)");
        for (auto& l : lists_) l.clear();
        return;
    }
    for (size_t i = 0; i < desc_list.size(); ++i) {
        if (desc_list[i].cached) {
            std::memcpy(static_cast<uint8_t*>(da.ptr) + i * sizeof(DescGpu), desc_list[i].cached, sizeof(DescGpu));
        } else {
            const DescGpu g = desc_gpu(*desc_list[i].def);
            std::memcpy(static_cast<uint8_t*>(da.ptr) + i * sizeof(DescGpu), &g, sizeof g);
        }
    }
    // #733 the wind disturbance records (binding 9), 3 float4 each; a 16-byte dummy without records.
    auto& wind_records = sc.wind_records;
    wind_records.assign(std::max<size_t>(disturbances_.size() * 12, 4), 0.0f);
    for (size_t i = 0; i < disturbances_.size(); ++i) {
        const WindDisturbance& r = disturbances_[i];
        float* q = &wind_records[i * 12];
        q[0] = r.position.x, q[1] = r.position.y, q[2] = r.position.z, q[3] = r.radius;
        q[4] = r.velocity.x, q[5] = r.velocity.y, q[6] = r.velocity.z, q[7] = r.strength;
        q[8] = r.alpha;
    }
    const rhi::UniformAlloc wa = frame.alloc_storage(wind_records.size() * sizeof(float));
    if (!wa) {
        log::errorf("particles", "frame ring full (wind disturbances)");
        for (auto& l : lists_) l.clear();
        return;
    }
    std::memcpy(wa.ptr, wind_records.data(), wind_records.size() * sizeof(float));
    auto make_set = [&](const rhi::UniformAlloc& em, const rhi::UniformAlloc& sp, const rhi::UniformAlloc& gr, const rhi::UniformAlloc& cb) {
        const VkDescriptorSet set = frame.descriptors(0).allocate(set0_);
        if (!set) return set;
        VkDescriptorBufferInfo bi[11] = {{particles_.handle, 0, VK_WHOLE_SIZE}, {order_.handle, 0, VK_WHOLE_SIZE},
                                         {death_.handle, 0, VK_WHOLE_SIZE},     range_of(em),
                                         range_of(da),                          range_of(sp),
                                         range_of(gr),                          range_of(cb),
                                         {heights_.handle, 0, VK_WHOLE_SIZE},   range_of(wa),
                                         {draw_args_.handle, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet w[11];
        for (uint32_t i = 0; i < 11; ++i) {
            w[i] = rhi::vk_struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            w[i].dstSet = set;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = i == 7 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[i].pBufferInfo = &bi[i];
        }
        fn.vkUpdateDescriptorSets(ctx_->device(), 11, w, 0, nullptr);
        return set;
    };
    auto alloc_copy = [&](const void* data, size_t bytes) {
        rhi::UniformAlloc a = frame.alloc_storage(std::max<size_t>(bytes, 16));
        if (a && bytes) std::memcpy(a.ptr, data, bytes);
        return a;
    };
    auto alloc_fc = [&](const FrameConsts& c) {
        rhi::UniformAlloc a = frame.alloc_uniform(sizeof c);
        if (a) std::memcpy(a.ptr, &c, sizeof c);
        return a;
    };
    const VkPipelineStageFlags2 cs = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    const VkAccessFlags2 rw = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    auto barrier = [&](VkPipelineStageFlags2 src, VkAccessFlags2 sa, VkPipelineStageFlags2 dst, VkAccessFlags2 dacc) {
        const VkMemoryBarrier2 mb = rhi::memory_barrier(src, sa, dst, dacc);
        rhi::cmd_barrier(fn, cmd, {}, {}, std::span<const VkMemoryBarrier2>(&mb, 1));
    };
    // Previous frames' draws / dispatches (same queue, earlier in submission order) before this frame's writes.
    barrier(VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | cs, rw, cs, rw);
    auto bind = [&](VkPipeline p, VkDescriptorSet set) {
        fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p);
        fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    };
    const uint32_t empty16[4] = {0, 0, 0, 0};
    // ---- Packets in order: clears, CSUpdate, CSSpawn.
    auto& ems = sc.ems;
    auto& groups = sc.groups;
    for (const UpdatePacket& p : packets) {
        ems.clear();
        ems.reserve(p.emitters.size());
        groups.clear();  // (entry, first) pairs or (first particle, count) pairs
        for (const ClearRange& c : p.clears)
            for (uint32_t o = 0; o < c.count; o += 64) {
                groups.push_back(c.base + o);
                groups.push_back(std::min<uint32_t>(64u, c.count - o));
            }
        const auto clear_groups = static_cast<uint32_t>(groups.size() / 2);
        for (size_t i = 0; i < p.emitters.size(); ++i) {
            const PacketEmitter& pe = p.emitters[i];
            EmitterGpu g{};
            g.info[0] = pe.base;
            g.info[1] = pe.pool;
            g.info[2] = desc_of(pe.def, nullptr);
            g.info[3] = pe.parent_base >= 0 ? kEParent : 0u;
            g.link[0] = pe.parent_base;
            g.link[1] = static_cast<int32_t>(pe.base);
            rows(pe.prev, g.prev);
            rows(pe.cur, g.cur);
            g.vel_d[0] = pe.velocity.x;
            g.vel_d[1] = pe.velocity.y;
            g.vel_d[2] = pe.velocity.z;
            g.vel_d[3] = pe.d;  // the system's own step (throttled systems step with their gathered d)
            for (float& c : g.color) c = 1.0f;
            if (pe.line_shape) {  // #1215 (0x172df0): update only: the colour slot carries radius, length, fraction
                g.info[3] |= kELineShape;
                g.color[0] = pe.line[0];
                g.color[1] = pe.line[1];
                g.color[2] = pe.line[2];
            }
            ems.push_back(g);
            for (uint32_t o = 0; o < pe.pool; o += 64) {
                groups.push_back(static_cast<uint32_t>(i));
                groups.push_back(o);
            }
        }
        const auto total_groups = static_cast<uint32_t>(groups.size() / 2);
        const rhi::UniformAlloc em = alloc_copy(ems.empty() ? static_cast<const void*>(empty16) : ems.data(),
                                                ems.empty() ? 16 : ems.size() * sizeof(EmitterGpu));
        const rhi::UniformAlloc sp = alloc_copy(p.spawns.empty() ? static_cast<const void*>(empty16) : p.spawns.data(),
                                                p.spawns.empty() ? 16 : p.spawns.size() * sizeof(SpawnRecord));
        if (clear_groups > 0) {
            const rhi::UniformAlloc gr = alloc_copy(groups.data(), clear_groups * 8u);
            FrameConsts c = fc;
            c.counts[1] = clear_groups;
            const rhi::UniformAlloc cb = alloc_fc(c);
            if (!em || !sp || !gr || !cb) break;
            const VkDescriptorSet set = make_set(em, sp, gr, cb);
            if (!set) break;
            bind(cs_clear_, set);
            fn.vkCmdDispatch(cmd, clear_groups, 1, 1);
            barrier(cs, rw, cs, rw);
        }
        if (!(p.d > 0.0f) || p.emitters.empty()) continue;
        ++stats_.updates;
        const uint32_t upd_groups = total_groups - clear_groups;
        const rhi::UniformAlloc gr = alloc_copy(groups.data() + clear_groups * 2u, std::max<size_t>(upd_groups, 1) * 8u);
        FrameConsts c = fc;
        c.wind[3] = p.d;
        c.counts[0] = static_cast<uint32_t>(p.spawns.size());
        c.counts[1] = upd_groups;
        const rhi::UniformAlloc cb = alloc_fc(c);
        if (!em || !sp || !gr || !cb) {
            log::errorf("particles", "frame ring full (packet)");
            break;
        }
        const VkDescriptorSet set = make_set(em, sp, gr, cb);
        if (!set) break;
        if (upd_groups > 0) {
            bind(cs_update_, set);
            fn.vkCmdDispatch(cmd, upd_groups, 1, 1);
            barrier(cs, rw, cs, rw);
            stats_.update_groups += upd_groups;
        }
        if (!p.spawns.empty()) {
            bind(cs_spawn_, set);
            fn.vkCmdDispatch(cmd, static_cast<uint32_t>((p.spawns.size() + 63) / 64), 1, 1);
            barrier(cs, rw, cs, rw);
            stats_.spawns += static_cast<uint32_t>(p.spawns.size());
        }
    }
    // ---- Draw table; #1957 every drawn emitter's particle order and indirect draw: one dispatch for the unsorted emitters
    // and one for the sorted ones. Their groups write disjoint ranges, so nothing separates the two.
    if (draw_table.size() > kMaxDrawEntries) {
        log::errorf("particles", "%zu emitters to draw, %u at most: none drawn", draw_table.size(), kMaxDrawEntries);
        for (auto& l : lists_) l.clear();
    } else if (!draw_table.empty()) {
        groups.clear();  // (entry, 0) pairs: the unsorted emitters', then the sorted ones'
        for (const auto* entries : {&compact_entries, &sort_entries})
            for (const uint32_t e : *entries) groups.insert(groups.end(), {e, 0u});
        const rhi::UniformAlloc em = alloc_copy(draw_table.data(), draw_table.size() * sizeof(EmitterGpu));
        const rhi::UniformAlloc sp = alloc_copy(empty16, 16), gr = alloc_copy(groups.data(), groups.size() * sizeof(uint32_t));
        const rhi::UniformAlloc cb = alloc_fc(fc);
        if (em && sp && gr && cb) draw_set_ = make_set(em, sp, gr, cb);
        if (!draw_set_) {
            log::errorf("particles", "frame ring / descriptor pool full (draw table)");
            for (auto& l : lists_) l.clear();
        } else {
            auto order = [&](VkPipeline p, uint32_t first_group, const std::vector<uint32_t>& entries) {
                if (entries.empty()) return 0u;
                bind(p, draw_set_);
                const Push pc{first_group, 0, 0, 0};
                fn.vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                      sizeof pc, &pc);
                fn.vkCmdDispatch(cmd, static_cast<uint32_t>(entries.size()), 1, 1);
                return 1u;
            };
            stats_.compact_dispatches = order(cs_compact_, 0, compact_entries);
            stats_.sort_dispatches = order(cs_sort_, static_cast<uint32_t>(compact_entries.size()), sort_entries);
            stats_.sorted_emitters = static_cast<uint32_t>(sort_entries.size());
        }
    }
    // Compute writes before the indirect draws and their vertex shader reads (and the next frame's compute).
    barrier(cs, rw, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | cs, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | rw);
    stats_.textures = static_cast<uint32_t>(textures_.size());
}

bool ParticleRenderer::has(PhaseBucket bucket) const {
    if (!draw_set_) return false;
    switch (bucket) {
        case PhaseBucket::Water: return !lists_[0].empty();
        case PhaseBucket::Transparent: return !lists_[1].empty();
        case PhaseBucket::Heat: return !lists_[2].empty();
        default: return false;
    }
}

bool ParticleRenderer::has_layer(SceneLayer layer) const {
    if (!draw_set_) return false;
    switch (layer) {
        case SceneLayer::Midground: return !lists_[3].empty();
        case SceneLayer::Midforeground: return !lists_[4].empty();
        default: return false;
    }
}

uint32_t ParticleRenderer::draw_count(PhaseBucket bucket) const {
    return draw_set_ && bucket == PhaseBucket::Transparent ? static_cast<uint32_t>(lists_[1].size()) : 0u;
}

float ParticleRenderer::draw_distance(PhaseBucket bucket, uint32_t index) const {
    return bucket == PhaseBucket::Transparent && index < lists_[1].size() ? lists_[1][index].distance : 0.0f;
}

void ParticleRenderer::draw(const SceneHookPass& p) { draw_range(p, 0, UINT32_MAX); }

// #1374 the reactive mask: the main scene's Water / Transparent systems again, only their reactive emitters (additive,
// blended weather), in the same order with the same draw table and textures; the MAX blend makes the order irrelevant.
uint32_t ParticleRenderer::draw_reactive(const SceneHookPass& p) {
    if (!ctx_ || !draw_set_ || !p.frame || !enabled_) return 0;
    const rhi::DeviceFns& fn = ctx_->vkd();
    const VkCommandBuffer cmd = p.cmd;
    uint32_t draws = 0;
    VkPipeline bound = VK_NULL_HANDLE;
    VkDescriptorSet bound_tex = VK_NULL_HANDLE;
    const auto& all_items = scratch_->draw_items;
    for (const int li : {0, 1}) {
        for (const SystemDraw& s : lists_[li]) {
            for (uint32_t di = 0; di < s.item_count; ++di) {
                const DrawItem& d = all_items[s.first_item + di];
                if (!d.reactive) continue;
                const VkPipeline pl = pipeline(d.mode, p, true);
                if (!pl) continue;
                if (draws == 0) {  // viewport with negative height (camera.hpp: D3D clip-space Y up), as draw_range
                    const VkViewport vp{0.0f, static_cast<float>(p.height), static_cast<float>(p.width), -static_cast<float>(p.height), 0.0f, 1.0f};
                    const VkRect2D sc{{0, 0}, {p.width, p.height}};
                    fn.vkCmdSetViewport(cmd, 0, 1, &vp);
                    fn.vkCmdSetScissor(cmd, 0, 1, &sc);
                    fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &draw_set_, 0, nullptr);
                }
                if (pl != bound) {
                    fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl);
                    bound = pl;
                }
                const VkDescriptorSet ts = texture_set(*p.frame, d.tex, d.bump);
                if (!ts) continue;
                if (ts != bound_tex) {
                    fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 1, 1, &ts, 0, nullptr);
                    bound_tex = ts;
                }
                const Push pc{d.entry, d.mode, fog_on_ ? 1u : 0u, 0u};
                fn.vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                      sizeof pc, &pc);
                fn.vkCmdDrawIndirect(cmd, draw_args_.handle, d.entry * sizeof(VkDrawIndirectCommand), 1, sizeof(VkDrawIndirectCommand));
                ++draws;
            }
        }
    }
    stats_.reactive_draws += draws;
    return draws;
}

void ParticleRenderer::draw_range(const SceneHookPass& p, uint32_t begin, uint32_t end) {
    if (!ctx_ || !draw_set_ || !p.frame) return;
    const int li = p.layer == SceneLayer::Midground            ? 3
                   : p.layer == SceneLayer::Midforeground      ? 4
                   : p.bucket == PhaseBucket::Water            ? 0
                   : p.bucket == PhaseBucket::Transparent      ? 1
                   : p.bucket == PhaseBucket::Heat             ? 2
                                                               : -1;
    if (li < 0 || lists_[li].empty()) return;
    end = std::min<uint32_t>(end, static_cast<uint32_t>(lists_[li].size()));
    if (begin >= end) return;
    const rhi::DeviceFns& fn = ctx_->vkd();
    const VkCommandBuffer cmd = p.cmd;
    bool state_bound = false;
    VkPipeline bound = VK_NULL_HANDLE;
    VkDescriptorSet bound_tex = VK_NULL_HANDLE;
    const auto& all_items = scratch_->draw_items;
    for (uint32_t si = begin; si < end; ++si) {
        const SystemDraw& s = lists_[li][si];
        for (uint32_t di = 0; di < s.item_count; ++di) {
            const DrawItem& d = all_items[s.first_item + di];
            const VkPipeline pl = pipeline(d.mode, p);
            if (!pl) continue;
            const VkDescriptorSet ts = texture_set(*p.frame, d.tex, d.bump);
            if (!ts) continue;
            if (!state_bound) {
                // Viewport with negative height (camera.hpp: D3D clip-space Y up); set 0 is shared by all 5 particle pipelines.
                const VkViewport vp{0.0f, static_cast<float>(p.height), static_cast<float>(p.width), -static_cast<float>(p.height), 0.0f, 1.0f};
                const VkRect2D sc{{0, 0}, {p.width, p.height}};
                fn.vkCmdSetViewport(cmd, 0, 1, &vp);
                fn.vkCmdSetScissor(cmd, 0, 1, &sc);
                fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &draw_set_, 0, nullptr);
                state_bound = true;
            }
            if (pl != bound) {
                fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl);
                bound = pl;
            }
            if (ts != bound_tex) {
                fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 1, 1, &ts, 0, nullptr);
                bound_tex = ts;
            }
            const Push pc{d.entry, d.mode, fog_on_ && li != 2 ? 1u : 0u, bump_specular_ ? 1u : 0u};
            fn.vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                  sizeof pc, &pc);
            fn.vkCmdDrawIndirect(cmd, draw_args_.handle, d.entry * sizeof(VkDrawIndirectCommand), 1, sizeof(VkDrawIndirectCommand));
            ++stats_.draw_calls;
            if (li == 0) ++stats_.water_draws;
            else if (li == 1) ++stats_.transparent_draws;
            else if (li == 2) ++stats_.heat_draws;
            else if (li == 3) ++stats_.midground_draws;
            else ++stats_.midforeground_draws;
        }
    }
}

}  // namespace alamo::render::particles
