// alamo_render - SMAA 1x on the GPU [port] (internal; RecordOptions::smaa). The original has no post-process
// anti-aliasing. Subpixel Morphological Anti-Aliasing (Jimenez et al., third_party/smaa, MIT licence) at one fixed
// quality (the reference HIGH preset), run by RendererCore::render() at the end of the post chain - after the TAA resolve
// when both are on:
//   1. luma edge detection of the scene colour -> edges (RG8);
//   2. blending weights from the edges and the two lookup textures (area 160 x 560 RG8, search 64 x 16 R8; uploaded with
//      the first frame) -> weights (RGBA8);
//   3. neighbourhood blending of the scene colour with the weights -> another image of its size: the caller's (no copy
//      out is left to do), or SceneTexture when a render-scaled scene still has to be stretched.
// Shaders: render/shaders/smaa_pass.hlsl. "smaa" GPU timer scope.
#pragma once
#include <cstdint>
#include <vector>

#include "alamo/rhi/rhi.hpp"

namespace alamo::render {

class SmaaPass {
public:
    SmaaPass() = default;
    ~SmaaPass() { shutdown(); }
    SmaaPass(const SmaaPass&) = delete;
    SmaaPass& operator=(const SmaaPass&) = delete;

    // `cache`: the renderer's built-in pipeline cache (RendererCore::builtin_.cache), outliving the pass.
    bool init(rhi::Context& ctx, rhi::Allocator& alloc, const rhi::PipelineCache& cache);
    void shutdown();  // GPU idle
    // #1887 Builds the pipelines record() would build first for these formats (RendererCore's warm-up job, before the
    // render thread adopts the pass). False when one could not be created (logged).
    bool warm(VkFormat target_format) { return blend_pipeline(target_format) != VK_NULL_HANDLE; }
    // Records outside rendering. The `scene` colour (any tracked state; left in ShaderRead) is anti-aliased into `dst`
    // (view `dst_view`, the scene's extent, another image), taken from `dst.before` and left in `dst.after`. False (both
    // untouched) when the sizes differ or a target, descriptor set, lookup texture or pipeline is missing.
    bool record(VkCommandBuffer cmd, rhi::RenderTarget& scene, const rhi::CopyImage& dst, VkImageView dst_view);

private:
    struct Push;
    VkPipeline pipeline(int which, VkFormat color_format);  // 0 edges, 1 weights, 2 blend
    VkPipeline blend_pipeline(VkFormat format);  // cached per target format
    bool ensure_targets(VkExtent2D ext);
    bool ensure_lookup(const rhi::DeviceFns& fn, VkCommandBuffer cmd);
    void write_sets(VkImageView scene_view);

    rhi::Context* ctx_ = nullptr;
    rhi::Allocator* alloc_ = nullptr;
    const rhi::PipelineCache* cache_ = nullptr;
    rhi::SamplerCache samplers_;
    rhi::DescriptorAllocator pool_;  // three long-lived sets (rewritten only when a view changes)
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline edge_pipe_ = VK_NULL_HANDLE, weights_pipe_ = VK_NULL_HANDLE;
    struct Blend {
        VkFormat format;
        VkPipeline pipe;
    };
    std::vector<Blend> blend_;  // per target format (kept until shutdown: frames in flight may use them)
    VkDescriptorSet sets_[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};  // edges, weights, blend
    VkImageView set_views_[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};  // scene, edges, weights they hold
    rhi::RenderTarget edges_, weights_;
    rhi::Image area_, search_;
    rhi::Buffer staging_;  // lookup texture bytes; kept until shutdown (the upload is recorded into a frame)
    bool lookup_ready_ = false, lookup_failed_ = false;
};

}  // namespace alamo::render
