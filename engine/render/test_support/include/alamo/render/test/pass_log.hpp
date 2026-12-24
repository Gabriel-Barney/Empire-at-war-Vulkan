// The dynamic-rendering passes a frame records (#1952, #1953): their load, store and resolve choices and whether they draw.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

#include "alamo/rhi/context.hpp"

namespace alamo::render::test {

// The passes recorded through `ctx` while the log lives. One log at a time: the hooks are plain function pointers.
class PassLog {
public:
    struct Pass {
        VkAttachmentLoadOp load;
        VkAttachmentStoreOp store;
        bool resolves;
        uint32_t draws;
    };

    explicit PassLog(const rhi::Context& ctx) : fns_(const_cast<rhi::DeviceFns&>(ctx.vkd())) {  // the context itself is not const
        real_ = fns_;
        passes_.clear();
        draws_ = 0;
        fns_.vkCmdBeginRendering = [](VkCommandBuffer cmd, const VkRenderingInfo* ri) {
            Pass p{VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, false, draws_};
            if (ri->colorAttachmentCount) {
                p.load = ri->pColorAttachments[0].loadOp;
                p.store = ri->pColorAttachments[0].storeOp;
                p.resolves = ri->pColorAttachments[0].resolveMode != VK_RESOLVE_MODE_NONE;
            }
            if (ri->pDepthAttachment) p.resolves = p.resolves || ri->pDepthAttachment->resolveMode != VK_RESOLVE_MODE_NONE;
            passes_.push_back(p);
            real_.vkCmdBeginRendering(cmd, ri);
        };
        fns_.vkCmdEndRendering = [](VkCommandBuffer cmd) {
            passes_.back().draws = draws_ - passes_.back().draws;
            real_.vkCmdEndRendering(cmd);
        };
        fns_.vkCmdDraw = [](VkCommandBuffer cmd, uint32_t v, uint32_t i, uint32_t fv, uint32_t fi) {
            ++draws_;
            real_.vkCmdDraw(cmd, v, i, fv, fi);
        };
        fns_.vkCmdDrawIndirect = [](VkCommandBuffer cmd, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) {
            ++draws_;
            real_.vkCmdDrawIndirect(cmd, b, o, n, s);
        };
        fns_.vkCmdDrawIndexed = [](VkCommandBuffer cmd, uint32_t n, uint32_t i, uint32_t f, int32_t v, uint32_t fi) {
            ++draws_;
            real_.vkCmdDrawIndexed(cmd, n, i, f, v, fi);
        };
    }
    ~PassLog() { fns_ = real_; }
    PassLog(const PassLog&) = delete;
    PassLog& operator=(const PassLog&) = delete;

    const std::vector<Pass>& passes() const { return passes_; }
    template <typename F>
    int count(F&& f) const {
        return static_cast<int>(std::count_if(passes_.begin(), passes_.end(), f));
    }
    int not_loaded() const { return count([](const Pass& p) { return p.load == VK_ATTACHMENT_LOAD_OP_DONT_CARE; }); }
    int resolves() const { return count([](const Pass& p) { return p.resolves; }); }
    int empty_resolves() const { return count([](const Pass& p) { return p.resolves && p.draws == 0; }); }

private:
    rhi::DeviceFns& fns_;
    static inline rhi::DeviceFns real_;
    static inline std::vector<Pass> passes_;  // begun and ended on the frame's own command buffer only
    static inline std::atomic<uint32_t> draws_ = 0;  // secondaries record on worker threads
};

}  // namespace alamo::render::test
