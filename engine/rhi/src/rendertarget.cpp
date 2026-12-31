#include "alamo/rhi/rendertarget.hpp"

#include <algorithm>

#include "alamo/core/log.hpp"
#include "alamo/rhi/context.hpp"

namespace alamo::rhi {

void cmd_stretch_rect(const DeviceFns& fn, VkCommandBuffer cmd, const CopyImage& src, const CopyImage& dst,
                      VkFilter filter) {
    const VkImageSubresourceRange src_range{src.aspect, 0, 1, 0, 1};
    const VkImageSubresourceRange dst_range{dst.aspect, 0, 1, 0, 1};
    VkImageMemoryBarrier2 pre[2];
    uint32_t n = 0;
    if (src.before != ImageState::TransferSrc) pre[n++] = transition(src.image, src.before, ImageState::TransferSrc, src_range);
    // dst contents are fully overwritten: discard (Undefined) unless the caller says otherwise.
    if (dst.before != ImageState::TransferDst) pre[n++] = transition(dst.image, dst.before, ImageState::TransferDst, dst_range);
    cmd_barrier(fn, cmd, std::span<const VkImageMemoryBarrier2>(pre, n));

    const bool same = src.extent.width == dst.extent.width && src.extent.height == dst.extent.height &&
                      src.format == dst.format;
    if (same) {
        auto region = vk_struct<VkImageCopy2>(VK_STRUCTURE_TYPE_IMAGE_COPY_2);
        region.srcSubresource = {src.aspect, 0, 0, 1};
        region.dstSubresource = {dst.aspect, 0, 0, 1};
        region.extent = {src.extent.width, src.extent.height, 1};
        auto ci = vk_struct<VkCopyImageInfo2>(VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2);
        ci.srcImage = src.image;
        ci.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        ci.dstImage = dst.image;
        ci.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ci.regionCount = 1;
        ci.pRegions = &region;
        fn.vkCmdCopyImage2(cmd, &ci);
    } else {
        auto region = vk_struct<VkImageBlit2>(VK_STRUCTURE_TYPE_IMAGE_BLIT_2);
        region.srcSubresource = {src.aspect, 0, 0, 1};
        region.dstSubresource = {dst.aspect, 0, 0, 1};
        region.srcOffsets[1] = {static_cast<int32_t>(src.extent.width), static_cast<int32_t>(src.extent.height), 1};
        region.dstOffsets[1] = {static_cast<int32_t>(dst.extent.width), static_cast<int32_t>(dst.extent.height), 1};
        auto bi = vk_struct<VkBlitImageInfo2>(VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2);
        bi.srcImage = src.image;
        bi.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        bi.dstImage = dst.image;
        bi.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        bi.regionCount = 1;
        bi.pRegions = &region;
        bi.filter = filter;
        fn.vkCmdBlitImage2(cmd, &bi);
    }

    VkImageMemoryBarrier2 post[2];
    n = 0;
    if (src.after != ImageState::TransferSrc) post[n++] = transition(src.image, ImageState::TransferSrc, src.after, src_range);
    if (dst.after != ImageState::TransferDst) post[n++] = transition(dst.image, ImageState::TransferDst, dst.after, dst_range);
    cmd_barrier(fn, cmd, std::span<const VkImageMemoryBarrier2>(post, n));
}

// ---------------------------------------------------------------------------------------------

RenderTarget::~RenderTarget() { shutdown(); }

bool RenderTarget::init(Allocator& alloc, const RenderTargetDesc& desc, VkExtent2D reference) {
    shutdown();
    alloc_ = &alloc;
    desc_ = desc;
    extent_ = {0, 0};
    return resize(reference) || has_color() || has_depth();
}

bool RenderTarget::resize(VkExtent2D reference) {
    if (!alloc_) return false;
    VkExtent2D e{desc_.width, desc_.height};
    if (!desc_.width || !desc_.height) {
        e.width = std::max(1u, static_cast<uint32_t>(static_cast<float>(reference.width) * desc_.scale));
        e.height = std::max(1u, static_cast<uint32_t>(static_cast<float>(reference.height) * desc_.scale));
    }
    if (e.width == extent_.width && e.height == extent_.height && (has_color() || has_depth())) return false;
    destroy_images();
    extent_ = e;
    return create();
}

bool RenderTarget::create() {
    if (desc_.color != Format::Undefined) {
        ImageDesc id;
        id.format = desc_.color;
        id.width = extent_.width;
        id.height = extent_.height;
        id.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                   VK_IMAGE_USAGE_TRANSFER_DST_BIT | desc_.extra_color_usage;
        id.samples = desc_.samples;
        id.name = desc_.name;
        if (!alloc_->create_image(id, color_)) return false;
    }
    if (desc_.depth != Format::Undefined) {
        ImageDesc id;
        id.format = desc_.depth;
        id.width = extent_.width;
        id.height = extent_.height;
        id.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (desc_.sample_depth) id.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        id.samples = desc_.samples;
        id.name = desc_.name;
        if (!alloc_->create_image(id, depth_)) {
            destroy_images();
            return false;
        }
        if (desc_.samples != VK_SAMPLE_COUNT_1_BIT) {
            auto resolve = vk_struct<VkPhysicalDeviceDepthStencilResolveProperties>(
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES);
            auto props = vk_struct<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
            props.pNext = &resolve;
            const Context& ctx = alloc_->context();
            ctx.vki().vkGetPhysicalDeviceProperties2(ctx.physical_device(), &props);
            depth_only_resolve_ = resolve.independentResolveNone == VK_TRUE;
        }
    }
    color_state_ = depth_state_ = ImageState::Undefined;
    return true;
}

void RenderTarget::destroy_images() {
    if (!alloc_) return;
    if (color_) alloc_->destroy(color_);
    if (depth_) alloc_->destroy(depth_);
    color_state_ = depth_state_ = ImageState::Undefined;
}

void RenderTarget::shutdown() {
    destroy_images();
    alloc_ = nullptr;
    extent_ = {0, 0};
}

namespace {
VkImageMemoryBarrier2 take(const Image& image, ImageState& state, bool& discard, ImageState to) {
    VkImageMemoryBarrier2 b = transition(image.handle, state, to, image.range());
    if (discard) b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    discard = false;
    state = to;
    return b;
}
}  // namespace

VkImageMemoryBarrier2 RenderTarget::color_barrier(ImageState to) { return take(color_, color_state_, discard_color_, to); }
VkImageMemoryBarrier2 RenderTarget::depth_barrier(ImageState to) { return take(depth_, depth_state_, discard_depth_, to); }

void RenderTarget::transition_color(const DeviceFns& fn, VkCommandBuffer cmd, ImageState to) {
    if (has_color() && color_state_ != to) cmd_barrier(fn, cmd, color_barrier(to));
}

void RenderTarget::transition_depth(const DeviceFns& fn, VkCommandBuffer cmd, ImageState to) {
    if (has_depth() && depth_state_ != to) cmd_barrier(fn, cmd, depth_barrier(to));
}

uint32_t RenderTarget::attachment_barriers(VkImageMemoryBarrier2* out, bool color, bool depth) {
    uint32_t n = 0;
    // transition() from an attachment state to itself is the write -> read + write same-layout barrier.
    if (color && has_color()) out[n++] = color_barrier(ImageState::ColorAttachment);
    if (depth && has_depth()) out[n++] = depth_barrier(ImageState::DepthAttachment);
    return n;
}

namespace {
constexpr VkAttachmentLoadOp to_vk(LoadOp op) {
    switch (op) {
        case LoadOp::Clear: return VK_ATTACHMENT_LOAD_OP_CLEAR;
        case LoadOp::DontCare: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        case LoadOp::Load: break;
    }
    return VK_ATTACHMENT_LOAD_OP_LOAD;
}
}  // namespace

void RenderTarget::begin(const DeviceFns& fn, VkCommandBuffer cmd, const RenderingOps& ops) {
    const bool depth = ops.depth && has_depth();
    RenderTarget* const color_dst = has_color() ? ops.resolve_color : nullptr;
    RenderTarget* const depth_dst = depth ? ops.resolve_depth : nullptr;
    depth_resolve_ = depth_dst;

    // Always from the tracked state (not Undefined), whatever the load op, so earlier sampling of this target (bloom
    // ping-pong, SceneTexture reuse) is ordered before the new writes.
    VkImageMemoryBarrier2 b[4];
    uint32_t n = attachment_barriers(b, true, depth);
    if (depth_dst) {
        // A depth resolve reads and writes in the colour-attachment-output stage, not in the fragment tests: the barriers of
        // both depth images cover that stage too.
        VkImageMemoryBarrier2& from = b[n - 1];
        from.dstStageMask |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        from.dstAccessMask |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
        VkImageMemoryBarrier2& to = b[n];
        n += depth_dst->attachment_barriers(&to, false, true);
        to.dstStageMask |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        to.dstAccessMask |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    }
    if (color_dst) n += color_dst->attachment_barriers(b + n, true, false);
    cmd_barrier(fn, cmd, std::span<const VkImageMemoryBarrier2>(b, n));

    const auto store = [](bool keep) { return keep ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE; };
    auto ca = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    ca.imageView = color_.attachment_view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = to_vk(ops.color_load);
    ca.storeOp = store(ops.store_color);
    ca.clearValue.color = {{ops.clear.color[0], ops.clear.color[1], ops.clear.color[2], ops.clear.color[3]}};
    if (color_dst) {
        ca.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        ca.resolveImageView = color_dst->color_.attachment_view;
        ca.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    auto da = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    da.imageView = depth_.attachment_view;
    da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    da.loadOp = to_vk(ops.depth_load);
    da.storeOp = store(ops.store_depth);
    da.clearValue.depthStencil = {ops.clear.depth, ops.clear.stencil};
    auto sa = da;
    if (depth_dst) {
        da.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;  // the one mode every device has
        da.resolveImageView = depth_dst->depth_.attachment_view;
        da.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        if (!depth_only_resolve_) {
            sa.resolveMode = da.resolveMode;
            sa.resolveImageView = da.resolveImageView;
            sa.resolveImageLayout = da.resolveImageLayout;
        }
    }

    auto ri = vk_struct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    ri.flags = ops.flags;
    ri.renderArea = {{0, 0}, extent_};
    ri.layerCount = 1;
    ri.colorAttachmentCount = has_color() ? 1u : 0u;
    ri.pColorAttachments = has_color() ? &ca : nullptr;
    const FormatInfo& dfi = format_info(desc_.depth);
    if (depth && dfi.depth) ri.pDepthAttachment = &da;
    if (depth && dfi.stencil) ri.pStencilAttachment = &sa;
    fn.vkCmdBeginRendering(cmd, &ri);
}

void RenderTarget::begin_whole(const DeviceFns& fn, VkCommandBuffer cmd, const RenderingOps& ops) {
    begin(fn, cmd, ops);
    const VkViewport vp{0, 0, static_cast<float>(extent_.width), static_cast<float>(extent_.height), 0, 1};
    const VkRect2D sc{{0, 0}, extent_};
    fn.vkCmdSetViewport(cmd, 0, 1, &vp);
    fn.vkCmdSetScissor(cmd, 0, 1, &sc);
}

void RenderTarget::begin_rendering(const DeviceFns& fn, VkCommandBuffer cmd, LoadOp load) {
    begin_whole(fn, cmd, {.color_load = load, .depth_load = load});
}

void RenderTarget::begin_rendering(const DeviceFns& fn, VkCommandBuffer cmd, const ClearValues* clear) {
    begin_whole(fn, cmd, {.color_load = LoadOp::Clear, .depth_load = LoadOp::Clear, .clear = *clear});
}

void RenderTarget::end_rendering(const DeviceFns& fn, VkCommandBuffer cmd) {
    fn.vkCmdEndRendering(cmd);
    if (!depth_resolve_) return;
    // The resolve ran in the colour-attachment-output stage, which later transitions from DepthAttachment do not wait on:
    // make its write visible to depth use of the resolved image, and order its read before the next write of this one.
    const StateInfo to = state_info(ImageState::DepthAttachment);
    const VkPipelineStageFlags2 resolve = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    const Image& dst = depth_resolve_->depth_;
    const VkImageMemoryBarrier2 b[2] = {
        image_barrier(dst.handle, to.layout, to.layout, resolve, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, to.stages, to.access,
                      dst.range()),
        image_barrier(depth_.handle, to.layout, to.layout, resolve, VK_ACCESS_2_NONE, to.stages, to.access, depth_.range())};
    cmd_barrier(fn, cmd, b);
    depth_resolve_ = nullptr;
}

void RenderTarget::copy_from(const DeviceFns& fn, VkCommandBuffer cmd, const CopyImage& src, VkFilter filter,
                             ImageState after) {
    if (!has_color()) return;
    CopyImage dst;
    dst.image = color_.handle;
    dst.extent = extent_;
    dst.format = color_.vk_format();
    dst.before = color_state_;  // tracked state: also orders after earlier reads (WAR)
    dst.after = after;
    cmd_stretch_rect(fn, cmd, src, dst, filter);
    set_color_state(after);
}

}  // namespace alamo::rhi
