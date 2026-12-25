#include "alamo/rhi/device_loss.hpp"

#include "alamo/core/log.hpp"
#include "alamo/rhi/context.hpp"

namespace alamo::rhi {

VkResult DeviceLoss::note(VkResult r, const char* call) {
    if (r != VK_ERROR_DEVICE_LOST) return r;
    const char* first = nullptr;
    if (call_.compare_exchange_strong(first, call, std::memory_order_acq_rel))
        log::errorf("rhi", "device lost: reported by %s", call);
    return r;
}

bool DeviceLoss::fails(DeviceOp op, const char* call) {
    if (lost()) return true;
    const uint8_t mask = bit(op);
    if (!(injected_.load(std::memory_order_acquire) & mask)) return false;
    injected_.fetch_and(static_cast<uint8_t>(~mask), std::memory_order_acq_rel);
    injected_loss_.store(true, std::memory_order_release);
    (void)note(VK_ERROR_DEVICE_LOST, call);
    return true;
}

void DeviceLoss::reset() {
    call_.store(nullptr, std::memory_order_release);
    injected_.store(0, std::memory_order_release);
    injected_loss_.store(false, std::memory_order_release);
}

void cmd_hang_for_testing(const Context& ctx, VkCommandBuffer cmd) {
    const auto ci = vk_struct<VkEventCreateInfo>(VK_STRUCTURE_TYPE_EVENT_CREATE_INFO);
    VkEvent never = VK_NULL_HANDLE;  // leaked: the device does not outlive this
    if (!vk_check(ctx.vkd().vkCreateEvent(ctx.device(), &ci, nullptr, &never), "vkCreateEvent")) return;
    ctx.vkd().vkCmdWaitEvents(cmd, 1, &never, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, nullptr, 0, nullptr, 0, nullptr);
}

}  // namespace alamo::rhi
