// alamo_render output gamma [port] (src/gamma.hpp, shaders/gamma.hlsl).
#include "gamma.hpp"

#include <cmath>
#include <memory>
#include <vector>

#include "alamo/core/log.hpp"
#include "full_screen_pass.hpp"
#include "render_internal.hpp"
#include "gamma_ps.h"
#include "gamma_vs.h"

namespace alamo::render {

namespace {
struct Push {
    float texel[4];
    float params[4];
};
static_assert(sizeof(Push) == 32);
constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;  // VS declares the block too
constexpr VkFormat kSwapchainFormat = VK_FORMAT_B8G8R8A8_UNORM;  // rhi::Swapchain's first choice; another one is built on first use
}  // namespace

bool GammaPass::init(rhi::Context& ctx, rhi::Allocator&, const rhi::PipelineCache& cache) {
    shutdown();
    ctx_ = &ctx;
    cache_ = &cache;
    samplers_.init(ctx);
    set_ = detail::create_sampled_image_layout(ctx);
    if (!set_) return false;
    layout_ = rhi::create_pipeline_layout(ctx, {&set_, 1}, sizeof(Push), kPushStages);
    if (!layout_) {
        log::errorf("render", "gamma pipeline layout could not be created");
        return false;
    }
    return true;
}

void GammaPass::shutdown() {
    if (!ctx_) return;
    const rhi::DeviceFns& fn = ctx_->vkd();
    for (const Pipeline& p : pipelines_) fn.vkDestroyPipeline(ctx_->device(), p.pipe, nullptr);
    pipelines_.clear();
    if (layout_) fn.vkDestroyPipelineLayout(ctx_->device(), layout_, nullptr);
    layout_ = VK_NULL_HANDLE;
    if (set_) fn.vkDestroyDescriptorSetLayout(ctx_->device(), set_, nullptr);
    set_ = VK_NULL_HANDLE;
    cache_ = nullptr;
    samplers_.shutdown();
    ctx_ = nullptr;
}

VkPipeline GammaPass::pipeline(VkFormat format) {
    for (const Pipeline& p : pipelines_)
        if (p.format == format) return p.pipe;
    const std::vector<uint32_t> vs = rhi::spirv_from_bytes({g_gamma_vs, sizeof(g_gamma_vs)});
    const std::vector<uint32_t> ps = rhi::spirv_from_bytes({g_gamma_ps, sizeof(g_gamma_ps)});
    rhi::GraphicsPipelineDesc d;
    d.vs_spirv = vs;
    d.fs_spirv = ps;
    d.vs_entry = "VSMain";
    d.fs_entry = "PSMain";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.color_formats = {&format, 1};
    d.layout = layout_;
    d.name = "render.gamma";
    const VkPipeline pipe = cache_->create_graphics(d);
    if (!pipe) {
        log::errorf("render", "gamma pipeline (format %d) could not be created", static_cast<int>(format));
        return VK_NULL_HANDLE;
    }
    pipelines_.push_back({format, pipe});
    return pipe;
}

bool GammaPass::warm(VkFormat format) { return pipeline(format) && pipeline(kSwapchainFormat); }

bool GammaPass::record(rhi::Frame& frame, VkCommandBuffer cmd, const rhi::CopyImage& src, VkImageView src_view, const rhi::CopyImage& dst,
                       VkImageView dst_view, float exponent) {
    if (!ctx_ || !src.image || !src_view || !dst.image || !dst_view || src.extent.width == 0 || src.extent.height == 0 ||
        dst.extent.width == 0 || dst.extent.height == 0)
        return false;
    const VkPipeline pipe = pipeline(dst.format);
    const VkSampler point = samplers_.get(rhi::SamplerKey::point_clamp());
    if (!pipe || !point) return false;
    const VkDescriptorSet set = frame.descriptors(0).allocate(set_);
    if (!set) return false;
    const rhi::DeviceFns& fn = ctx_->vkd();
    const VkDescriptorImageInfo ii{point, src_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = rhi::vk_struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    wr.dstSet = set;
    wr.dstBinding = 0;
    wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr.pImageInfo = &ii;
    fn.vkUpdateDescriptorSets(ctx_->device(), 1, &wr, 0, nullptr);
    if (src.before != rhi::ImageState::ShaderRead)
        rhi::cmd_barrier(fn, cmd, rhi::transition(src.image, src.before, rhi::ImageState::ShaderRead));
    detail::begin_full_screen(fn, cmd, dst.image, dst_view, dst.extent, dst.before, VK_ATTACHMENT_LOAD_OP_DONT_CARE);
    Push pc{};
    pc.texel[0] = 1.0f / static_cast<float>(src.extent.width);
    pc.texel[1] = 1.0f / static_cast<float>(src.extent.height);
    pc.texel[2] = static_cast<float>(src.extent.width) / static_cast<float>(dst.extent.width);
    pc.texel[3] = static_cast<float>(src.extent.height) / static_cast<float>(dst.extent.height);
    pc.params[0] = exponent;
    pc.params[1] = detail::unorm_dither_step(dst.format);  // pow() lands between levels: dither (materials/shaders/dither.hlsli)
    fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    fn.vkCmdPushConstants(cmd, layout_, kPushStages, 0, sizeof pc, &pc);
    fn.vkCmdDraw(cmd, 3, 1, 0, 0);
    fn.vkCmdEndRendering(cmd);
    if (src.after != rhi::ImageState::ShaderRead)
        rhi::cmd_barrier(fn, cmd, rhi::transition(src.image, rhi::ImageState::ShaderRead, src.after));
    if (dst.after != rhi::ImageState::ColorAttachment)
        rhi::cmd_barrier(fn, cmd, rhi::transition(dst.image, rhi::ImageState::ColorAttachment, dst.after));
    return true;
}

// ------------------------------------------------------------------------------------------- Renderer hook

bool RendererCore::draw_gamma(rhi::Frame& frame, VkCommandBuffer cmd, const rhi::CopyImage& src, VkImageView src_view,
                              const rhi::CopyImage& dst, VkImageView dst_view, float gamma) {
    if (!(gamma >= 0.25f && gamma <= 4.0f) || std::fabs(gamma - 1.0f) < 1e-3f) return false;  // identity: a copy does it
    if (!ctx_) return false;
    if (!gamma_ && builtin_.warm) gamma_ = builtin_.warm->gamma.take();
    if (!gamma_) {
        gamma_ = std::make_unique<GammaPass>();
        if (!gamma_->init(*ctx_, *alloc_, builtin_.cache)) {
            log::errorf("render", "gamma could not be initialised; frames are presented without it");
            gamma_.reset();
            return false;
        }
    }
    return gamma_->record(frame, cmd, src, src_view, dst, dst_view, 1.0f / gamma);
}

}  // namespace alamo::render
