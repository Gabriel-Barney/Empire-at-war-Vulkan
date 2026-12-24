// alamo_render - one full-screen draw into a caller's image (internal): gamma, frame fade and SMAA's blend share it.
#pragma once
#include "alamo/rhi/rhi.hpp"

namespace alamo::render::detail {

// Takes `image` from `from` to a colour attachment and begins dynamic rendering over all of it, viewport and scissor set
// (row 0 on top). Also barriers an image that is one already: dynamic rendering does not order one instance's writes
// before the next (#1349). `load`: LOAD to blend over the contents, DONT_CARE when the draw writes every pixel.
inline void begin_full_screen(const rhi::DeviceFns& fn, VkCommandBuffer cmd, VkImage image, VkImageView view, VkExtent2D extent,
                              rhi::ImageState from, VkAttachmentLoadOp load) {
    rhi::cmd_barrier(fn, cmd, rhi::transition(image, from, rhi::ImageState::ColorAttachment));
    auto ca = rhi::vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    ca.imageView = view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = load;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    auto ri = rhi::vk_struct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    ri.renderArea = {{0, 0}, extent};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    fn.vkCmdBeginRendering(cmd, &ri);
    VkViewport vp{};
    vp.width = static_cast<float>(extent.width);
    vp.height = static_cast<float>(extent.height);
    vp.maxDepth = 1.0f;
    fn.vkCmdSetViewport(cmd, 0, 1, &vp);
    const VkRect2D sc{{0, 0}, extent};
    fn.vkCmdSetScissor(cmd, 0, 1, &sc);
}

}  // namespace alamo::render::detail
