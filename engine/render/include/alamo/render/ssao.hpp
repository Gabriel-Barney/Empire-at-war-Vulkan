// alamo_render - [port] screen-space ambient occlusion (the original game renders none; render/shaders/ssao.hlsl).
// Off by default (RecordOptions::ambient_occlusion). Renderer::render() runs it after the opaque buckets and the
// stencil-shadow darken, before water / transparent / lasers / particles / post, so glass, glows and bloom keep
// their brightness. Depth only: half-res AO from the sampled scene depth, separable depth-aware blur, depth-aware
// upsample multiplied into the scene colour. Not run in galactic mode or space frames (no ground to occlude).
#pragma once
#include <cstdint>
#include <vector>

#include "alamo/render/camera.hpp"
#include "alamo/rhi/frame.hpp"
#include "alamo/rhi/memory.hpp"
#include "alamo/rhi/pipeline.hpp"
#include "alamo/rhi/rendertarget.hpp"
#include "alamo/rhi/sampler.hpp"

namespace alamo::rhi {
class Context;
struct PassMarks;
}  // namespace alamo::rhi

namespace alamo::render {

// Depth -> view-space reconstruction constants (the shader's push block rows) from a projection without x / y
// shear: perspective or orthographic, normal or reversed depth, sub-pixel offsets in m[0][2] / m[1][2] kept.
struct SsaoProjection {
    float p00 = 1, p11 = 1, p02 = 0, p12 = 0, p03 = 0, p13 = 0, p22 = 0, p23 = 0, p32 = 0, p33 = 1;
};
SsaoProjection ssao_projection(const Mat4& proj);
// CPU mirror of the shader's ViewPos: view-space position of screen uv (0,0 = top-left, y down) at depth d.
Float3 ssao_view_position(const SsaoProjection& k, float u, float v, float d);
// View-space point -> screen uv + depth (the inverse of ssao_view_position; tests).
void ssao_project(const SsaoProjection& k, const Float3& p, float& u, float& v, float& d);

// CPU mirror of PSGtao's visibility (ssao.hlsl) for one slice: a plane through the view direction V and a direction T
// perpendicular to it, in which the surface normal projects to nv V + nt T (nv > 0). The horizons are the cosines between V
// and the highest occluder on the +T and -T side (-1: none). `seen` is the cosine-weighted visibility between them, `open`
// that of the same slice without an occluder; a point's visibility is sum(seen) / sum(open) over its slices.
struct GtaoSlice {
    float seen = 0, open = 0;
};
GtaoSlice gtao_slice(float nv, float nt, float horizon_plus, float horizon_minus);

class SsaoPass {
public:
    SsaoPass() = default;
    ~SsaoPass();
    SsaoPass(const SsaoPass&) = delete;
    SsaoPass& operator=(const SsaoPass&) = delete;

    // `cache`: the renderer's built-in pipeline cache (RendererCore::builtin_.cache), outliving the pass.
    bool init(rhi::Context& ctx, rhi::Allocator& alloc, const rhi::PipelineCache& cache);
    void shutdown();  // caller makes sure the GPU is idle
    // #1887 Builds the pipelines record() would build first for these formats (RendererCore's warm-up job, before the
    // render thread adopts the pass). False when one could not be created (logged).
    bool warm(VkFormat color_format, VkSampleCountFlagBits samples) { return apply_pipeline(color_format, samples) != VK_NULL_HANDLE; }
    // Records outside rendering: `depth_src` depth -> DepthRead (left there; the next scene pass transitions it back),
    // AO + blur into the half-res targets (recreated on a size change), then the multiply into the colour of `scene`
    // (attached with `ops`; color_format = its format, `samples` its sample count; [port] MSAA: a multisampled scene with its
    // resolved depth in `depth_src`, else both the same target). `depth_empty` = the depth clear value (sky / nothing drawn: no AO).
    // strength 0..1 (0 = off), radius in world units. False (nothing applied) on a failed pipeline / allocation.
    bool record(rhi::Frame& frame, VkCommandBuffer cmd, rhi::RenderTarget& scene, rhi::RenderTarget& depth_src,
                const rhi::RenderingOps& ops, VkFormat color_format, VkSampleCountFlagBits samples,
                const ViewMatrices& view, float strength, float radius, float depth_empty, const rhi::PassMarks& marks,
                bool gtao = false, uint32_t noise_index = 0);

private:
    struct Push;
    VkPipeline pipeline(int which, VkFormat color_format, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT);  // 0 AO, 1 blur, 2 apply, 3 GTAO, 4 GTAO blur
    VkPipeline apply_pipeline(VkFormat color_format, VkSampleCountFlagBits samples);  // cached per format / sample count
    rhi::Context* ctx_ = nullptr;
    rhi::Allocator* alloc_ = nullptr;
    const rhi::PipelineCache* cache_ = nullptr;
    rhi::SamplerCache samplers_;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline ao_ = VK_NULL_HANDLE, blur_ = VK_NULL_HANDLE, gtao_ = VK_NULL_HANDLE, gtao_blur_ = VK_NULL_HANDLE;
    struct Apply {
        VkFormat format;
        VkSampleCountFlagBits samples;
        VkPipeline pipe;
    };
    std::vector<Apply> apply_;  // per scene colour format + sample count (kept until shutdown: frames in flight may use them)
    rhi::RenderTarget ao_a_, ao_b_;  // half res, RG16F (visibility, view distance)
};

}  // namespace alamo::render
