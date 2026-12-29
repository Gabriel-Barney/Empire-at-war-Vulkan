// alamo_render - the frame's last pass [port] (internal; RendererCore::draw_output): one full-screen draw of the
// finished frame into the image shown, dithered to the steps of that image's format. It also applies Options > Video > Gamma: the
// original sets the device gamma ramp (legacy docs/re/TERRAIN_WATER_POST.md 4.6: no shader pass found), the port raises every
// colour channel of the finished frame (world + HUD) to 1 / gamma, so the slider also covers menus.
#pragma once
#include <cstdint>
#include <vector>

#include "alamo/rhi/rhi.hpp"

namespace alamo::render {

class OutputPass {
public:
    OutputPass() = default;
    ~OutputPass() { shutdown(); }
    OutputPass(const OutputPass&) = delete;
    OutputPass& operator=(const OutputPass&) = delete;

    // `cache`: the renderer's built-in pipeline cache (RendererCore::builtin_.cache), outliving the pass. The pass owns no
    // image; the allocator is there because every built-in pass is made the same way.
    bool init(rhi::Context& ctx, rhi::Allocator& alloc, const rhi::PipelineCache& cache);
    void shutdown();  // GPU idle
    // #1887 Builds the pipelines record() would build first (RendererCore's warm-up job, before the render thread adopts the
    // pass): for a caller's image of `format` and for a swapchain image. False when one could not be created (logged).
    bool warm(VkFormat format);
    // Draws `src` (sampled through `src_view`) over the whole of `dst`, stretched when the sizes differ. Both images are
    // taken from their `before` and left in their `after` state. False (nothing recorded) when a descriptor or the
    // pipeline is missing.
    bool record(rhi::Frame& frame, VkCommandBuffer cmd, const rhi::CopyImage& src, VkImageView src_view, const rhi::CopyImage& dst,
                VkImageView dst_view, float exponent);

private:
    VkPipeline pipeline(VkFormat format);  // cached per target format

    rhi::Context* ctx_ = nullptr;
    const rhi::PipelineCache* cache_ = nullptr;
    rhi::SamplerCache samplers_;
    VkDescriptorSetLayout set_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    struct Pipeline {
        VkFormat format;
        VkPipeline pipe;
    };
    std::vector<Pipeline> pipelines_;  // kept until shutdown: frames in flight may use them
};

}  // namespace alamo::render
