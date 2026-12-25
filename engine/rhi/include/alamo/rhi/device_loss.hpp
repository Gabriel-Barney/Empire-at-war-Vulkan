// Device loss (VK_ERROR_DEVICE_LOST: the GPU hung, faulted or its driver was reset). The Context owns one DeviceLoss and
// every call that can report the loss goes through it: queue submits, acquire and present, device and swapchain creation, fence,
// timeline and present waits, query reads and idle waits. The first report sticks. From then on nothing is submitted, acquired or
// presented, and a wait still asks the driver (what is in flight must end before anything is destroyed) but fails. A wait
// that takes a timeout then lasts at most kLostWaitNs; the idle waits take none, and Vulkan has them return in finite time.
// Thread-safe.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>

#include "alamo/rhi/vk.hpp"

namespace alamo::rhi {

enum class DeviceOp : uint8_t { Submit, Acquire, Present, Wait };

class DeviceLoss {
public:
    static constexpr uint64_t kLostWaitNs = 2'000'000'000ull;

    bool lost() const { return call_.load(std::memory_order_acquire) != nullptr; }
    const char* call() const {  // the call that reported it first; "" = not lost
        const char* c = call_.load(std::memory_order_acquire);
        return c ? c : "";
    }

    bool injected() const { return injected_loss_.load(std::memory_order_acquire); }  // lost only for a test: the driver is fine

    // Records the loss when `r` is VK_ERROR_DEVICE_LOST. `call` must be a string literal. Returns r.
    VkResult note(VkResult r, const char* call);
    // Ask before the call (a queue call: under its lock, so no other thread's loss comes between): true when the device is lost already, or a test's injected loss comes due here (now recorded).
    bool fails(DeviceOp op, const char* call);
    // One driver wait, `wait(timeout_ns) -> VkResult`, under the rules above.
    template <class Wait>
    VkResult guard_wait(const char* call, uint64_t timeout_ns, Wait&& wait) {
        if (!fails(DeviceOp::Wait, call)) return note(wait(timeout_ns), call);
        (void)wait(std::min(timeout_ns, kLostWaitNs));
        return VK_ERROR_DEVICE_LOST;
    }

    // Test hook: the next call of kind `op` reports the loss without reaching the driver (a wait still waits).
    void inject_for_testing(DeviceOp op) { injected_.fetch_or(bit(op), std::memory_order_acq_rel); }
    void reset();  // a new device

private:
    static constexpr uint8_t bit(DeviceOp op) { return static_cast<uint8_t>(1u << static_cast<unsigned>(op)); }

    std::atomic<const char*> call_{nullptr};  // set once: the device is lost
    std::atomic<uint8_t> injected_{0};         // the calls to fail
    std::atomic<bool> injected_loss_{false};
};

// Test hook: the GPU stops here for good (it waits for an event nobody sets), so the driver resets the device after its
// time limit. That reset is real: every program using the GPU sees it.
class Context;
void cmd_hang_for_testing(const Context& ctx, VkCommandBuffer cmd);

}  // namespace alamo::rhi
