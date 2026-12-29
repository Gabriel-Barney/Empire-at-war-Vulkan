// Win32 surface + swapchain with resize / out-of-date handling. Requires a Context created with
// ContextDesc::presentation = true. One render-finished semaphore per swapchain image (indexed by
// the acquired image) so a semaphore is never re-signalled while a present may still wait on it.
// On recreate the presentation engine may still wait on the old semaphores after vkDeviceWaitIdle. With
// DeviceCaps::swapchain_maintenance1 every present signals a fence: recreate waits for those, then destroys the
// semaphores. Without it they are retired until every new image has been acquired once.
// A failed build leaves no swapchain (valid() false), never a partial one.
//
// [port] Exclusive full screen (SwapchainDesc::exclusive_fullscreen): when the device enabled VK_EXT_full_screen_exclusive
// (DeviceCaps::full_screen_exclusive) and the surface supports it on the window's monitor, the swapchain is created
// application-controlled and exclusive mode is acquired right after each build (the window must cover the monitor and be
// in the foreground; otherwise it stays a normal swapchain until acquire_exclusive() succeeds). Losing it (alt-tab) is
// reported as OutOfDate; the recreate that follows tries to acquire again. Without the extension it is a plain swapchain.
#pragma once
#include <cstdint>
#include <shared_mutex>
#include <span>
#include <vector>

#include "alamo/rhi/surface.hpp"
#include "alamo/rhi/vk.hpp"

namespace alamo::rhi {

class Context;

enum class PresentMode : uint8_t {
    Fifo,       // vsync (always available)
    Mailbox,    // low-latency vsync; falls back to Fifo
    Immediate,  // tearing; falls back to Mailbox then Fifo
};

struct SwapchainDesc {
    void* hinstance = nullptr;  // HINSTANCE
    void* hwnd = nullptr;       // HWND
    uint32_t width = 0, height = 0;  // used only when the surface does not dictate the extent
    PresentMode mode = PresentMode::Fifo;
    uint32_t min_images = 3;
    bool exclusive_fullscreen = false;  // [port] see above
};

// Error: any failure recreate() does not fix. DeviceLost: Context::device_lost(), nothing can be drawn any more.
enum class SwapchainStatus : uint8_t { Ok, Suboptimal, OutOfDate, Minimized, Error, DeviceLost };
inline bool swapchain_failed(SwapchainStatus s) { return s == SwapchainStatus::Error || s == SwapchainStatus::DeviceLost; }

// The formats a swapchain presents in, best first [port]. UNORM: the original renders gamma-space with no sRGB write (PORTING 3.2).
inline constexpr VkFormat kSwapchainFormats[] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
// The first of them in `offered` (not empty) with SRGB_NONLINEAR, else offered[0]. A monitor driven at 8 bits per channel gets
// no 10-bit image: a surface offers one whatever the monitor takes, and Windows or the display link then cuts off the two bits
// that a frame dithered to 10 bits needs. `monitor_bits` 0: not known.
VkSurfaceFormatKHR pick_surface_format(std::span<const VkSurfaceFormatKHR> offered, uint32_t monitor_bits);

class Swapchain {
public:
    Swapchain() = default;
    ~Swapchain();
    Swapchain(const Swapchain&) = delete;
    Swapchain& operator=(const Swapchain&) = delete;

    bool init(Context& ctx, const SwapchainDesc& desc);
    void shutdown();
    // Rebuilds for the new size (waits for the device to idle). A 0x0 size (minimized) leaves the
    // swapchain empty; acquire() then reports Minimized until a later recreate succeeds.
    bool recreate(uint32_t width, uint32_t height);
    void set_present_mode(PresentMode mode);  // applied on the next recreate
    void set_exclusive_fullscreen(bool on);   // applied on the next recreate
    // Acquires exclusive mode for the current swapchain when it was built for it and does not hold it (e.g. the window is
    // back in the foreground). True when it is held afterwards.
    bool acquire_exclusive();
    // True while the current swapchain holds exclusive full-screen mode.
    bool exclusive() const { return exclusive_held_; }

    // signal: binary semaphore signalled when the image is ready to be rendered. Suboptimal still
    // acquired the image and signals signal: render and present it (the submit waits on the
    // semaphore), then recreate. Never recreate between a Suboptimal acquire and that submit, or the
    // semaphore stays signalled with no waiter. OutOfDate/Minimized/Error signal nothing.
    SwapchainStatus acquire(VkSemaphore signal, uint32_t& image_index, uint64_t timeout_ns = UINT64_MAX);
    // Presents image_index waiting on render_finished(image_index). When present_id2_active() is true,
    // assigns the next monotonically increasing present ID (starting at 1 per swapchain generation)
    // and writes it to *out_present_id (if non-null) on Ok or Suboptimal.
    SwapchainStatus present(uint32_t image_index, uint64_t* out_present_id = nullptr);
    // Thread-safe wait for a present ID from `expected_generation` via vkWaitForPresent2KHR.
    // Holds a shared lock across the driver call so build()/shutdown() cannot destroy the swapchain
    // concurrently. Returns VK_ERROR_OUT_OF_DATE_KHR if inactive or if the generation no longer matches.
    VkResult wait_for_present2(uint64_t expected_generation, uint64_t present_id, uint64_t timeout_ns) const;

    // Main-thread-only accessors (mutated only in build()/shutdown() on the main thread).
    bool present_id2_active() const { return present_id2_active_; }
    bool present_wait2_active() const { return present_wait2_active_; }
    uint64_t generation() const { return generation_; }

    bool valid() const { return swapchain_ != VK_NULL_HANDLE; }
    VkFormat format() const { return format_; }
    VkExtent2D extent() const { return extent_; }
    uint32_t image_count() const { return static_cast<uint32_t>(images_.size()); }
    VkImage image(uint32_t i) const { return images_[i]; }
    VkImageView view(uint32_t i) const { return views_[i]; }
    VkSemaphore render_finished(uint32_t i) const { return render_finished_[i]; }
    size_t retired_semaphores() const { return retired_semaphores_.size(); }  // of replaced swapchains, not yet destroyed
    VkPresentModeKHR present_mode() const { return present_mode_; }
    // True when the surface offers `mode` (as of the last build; Fifo always). Mailbox / Immediate fall back otherwise.
    bool supports(PresentMode mode) const;
    VkImageUsageFlags usage() const { return usage_; }

private:
    bool build(uint32_t width, uint32_t height);
    bool exclusive_supported() const;  // the surface supports application-controlled exclusive mode on the window's monitor
    void release_exclusive();
    void destroy_images();   // views destroyed, render-finished semaphores too or retired
    void destroy_retired();
    VkFence take_present_fence();  // unsignalled; null when none could be created
    bool presents_finished();      // waits for present_fences_; false when they cannot tell

    Context* ctx_ = nullptr;
    SwapchainDesc desc_{};
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    VkPresentModeKHR present_mode_ = VK_PRESENT_MODE_FIFO_KHR;
    bool exclusive_built_ = false;  // the current swapchain was created application-controlled
    bool exclusive_held_ = false;
    std::vector<VkPresentModeKHR> surface_modes_;  // the surface's present modes (last build)
    VkImageUsageFlags usage_ = 0;
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    std::vector<VkSemaphore> render_finished_;
    // Semaphores of replaced swapchains, destroyed after retire_acquires_left_ more acquires
    // (one per image of the current swapchain) or at shutdown (see swapchain.cpp).
    std::vector<VkSemaphore> retired_semaphores_;
    uint32_t retire_acquires_left_ = 0;
    std::vector<VkFence> present_fences_;  // of this swapchain's presents, oldest first (DeviceCaps::swapchain_maintenance1)
    std::vector<VkFence> retired_fences_;  // of presents that did not finish in time; destroyed with retired_semaphores_
    mutable std::shared_mutex swapchain_mu_;  // shared during vkWaitForPresent2KHR; unique around destroy/rebuild/shutdown
    bool present_id2_active_ = false;
    bool present_wait2_active_ = false;
    uint64_t next_present_id_ = 1;
    uint64_t generation_ = 0;
};

}  // namespace alamo::rhi
