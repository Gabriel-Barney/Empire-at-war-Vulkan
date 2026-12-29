// Shared GPU scaffolding of the render-side test exes: engine/render/tests, render/galactic/tests,
// render/particles/tests and the ui draw tests. Header-only (INTERFACE target alamo_render_test_support), so exes built
// from several TUs define nothing twice. With alamo/test/support.hpp (CHECK, env_or_empty, data roots).
#pragma once
#include <cstdint>
#include <span>
#include <utility>

#include "alamo/render/offscreen.hpp"
#include "alamo/rhi/rhi.hpp"
#include "alamo/test/support.hpp"

namespace alamo::render::test {

// The device objects every GPU test owns. A test that also needs a renderer / HUD / GPU timer derives
// (`struct Gpu : render::test::GpuCore { render::Renderer renderer; };`): derived members are destroyed first, before
// the ring, uploader, allocator and context, as when they were declared last in one struct.
struct GpuCore {
    rhi::Context ctx;
    rhi::Allocator alloc;
    rhi::Uploader up;
    rhi::FrameRing ring;
};

// render::Offscreen with the tests' call shape, o.create(g, w, h) / o.destroy(g) for any Gpu with an `alloc`: colour
// (its `readback` fits 4 bytes per pixel), plus a D32F depth attachment when `Depth`.
template <bool Depth>
struct GpuOffscreen : render::Offscreen {
    template <class G>
    bool create(G& g, uint32_t width, uint32_t height, rhi::Format format = rhi::Format::RGBA8) {
        OffscreenDesc d;
        d.format = format;
        d.depth = Depth;
        return render::Offscreen::create(g.alloc, width, height, d);
    }
    template <class G>
    void destroy(G& g) {
        render::Offscreen::destroy(g.alloc);
    }
};
using OffscreenWithDepth = GpuOffscreen<true>;
using OffscreenColorOnly = GpuOffscreen<false>;

// Counts the image copies and blits (vkCmdCopyImage2, vkCmdBlitImage2) recorded through `ctx` while it lives. One at a
// time, on one recording thread.
class ImageCopyCounter {
public:
    explicit ImageCopyCounter(rhi::Context& ctx)
        : fn_(const_cast<rhi::DeviceFns&>(ctx.vkd())) {
        real_copy = fn_.vkCmdCopyImage2;
        real_blit = fn_.vkCmdBlitImage2;
        n = 0;
        fn_.vkCmdCopyImage2 = [](VkCommandBuffer cmd, const VkCopyImageInfo2* info) {
            ++n;
            real_copy(cmd, info);
        };
        fn_.vkCmdBlitImage2 = [](VkCommandBuffer cmd, const VkBlitImageInfo2* info) {
            ++n;
            real_blit(cmd, info);
        };
    }
    ~ImageCopyCounter() {
        fn_.vkCmdCopyImage2 = real_copy;
        fn_.vkCmdBlitImage2 = real_blit;
    }
    ImageCopyCounter(const ImageCopyCounter&) = delete;
    ImageCopyCounter& operator=(const ImageCopyCounter&) = delete;
    uint32_t take() { return std::exchange(n, 0u); }  // the count since the last take()

private:
    static inline PFN_vkCmdCopyImage2 real_copy = nullptr;
    static inline PFN_vkCmdBlitImage2 real_blit = nullptr;
    static inline uint32_t n = 0;
    rhi::DeviceFns& fn_;
};

// Finish a frame whose colour attachment was left in TransferSrc. The caller can then inspect the mapped pixels.
inline bool readback_color(GpuCore& g, rhi::Frame& frame, OffscreenColorOnly& o, const rhi::AcquireResult& acq) {
    VkCommandBuffer cmd = frame.cmd();
    const rhi::DeviceFns& fn = g.ctx.vkd();
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {o.w, o.h, 1};
    fn.vkCmdCopyImageToBuffer(cmd, o.color.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, o.readback.handle, 1, &copy);
    const VkBufferMemoryBarrier2 hb = rhi::buffer_barrier(o.readback.handle, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                          VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    rhi::cmd_barrier(fn, cmd, {}, std::span<const VkBufferMemoryBarrier2>(&hb, 1));
    VkSemaphoreSubmitInfo wait = rhi::semaphore_info(g.up.timeline(), acq.wait_value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    rhi::FrameSubmit fs;
    if (acq.wait_value) fs.waits = {&wait, 1};
    if (!g.ring.end_frame(frame, fs)) return false;
    g.ring.wait_idle();
    g.alloc.invalidate(o.readback.alloc);
    return true;
}

}  // namespace alamo::render::test
