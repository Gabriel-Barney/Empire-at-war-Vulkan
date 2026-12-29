#include "alamo/rhi/swapchain.hpp"

#include <algorithm>
#include <cwchar>
#include <mutex>
#include <utility>

#include "alamo/core/log.hpp"
#include "alamo/rhi/context.hpp"

#include <windows.h>
#include <vulkan/vulkan_win32.h>

namespace alamo::rhi {

namespace {
// The application-controlled exclusive-mode chain (swapchain create info and surface capability query share it).
struct ExclusiveChain {
    VkSurfaceFullScreenExclusiveInfoEXT info{};
    VkSurfaceFullScreenExclusiveWin32InfoEXT win32{};
    explicit ExclusiveChain(void* hwnd) {
        info.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT;
        info.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT;
        info.pNext = &win32;
        win32.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT;
        win32.hmonitor = MonitorFromWindow(static_cast<HWND>(hwnd), MONITOR_DEFAULTTONEAREST);
    }
    ExclusiveChain(const ExclusiveChain&) = delete;  // info.pNext points into this object
    ExclusiveChain& operator=(const ExclusiveChain&) = delete;
};

// Bits per colour channel the window's monitor is driven at; 0 when Windows does not tell.
uint32_t monitor_bits(void* hwnd) {
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof monitor;
    if (!GetMonitorInfoW(MonitorFromWindow(static_cast<HWND>(hwnd), MONITOR_DEFAULTTONEAREST), &monitor)) return 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> path;
    std::vector<DISPLAYCONFIG_MODE_INFO> mode;
    LONG result = ERROR_SUCCESS;
    do {  // again when a monitor was added between the two calls
        UINT32 paths = 0, modes = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) return 0;
        path.resize(paths);
        mode.resize(modes);
        result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr);
        path.resize(result == ERROR_SUCCESS ? paths : 0);
    } while (result == ERROR_INSUFFICIENT_BUFFER);
    for (const DISPLAYCONFIG_PATH_INFO& p : path) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof source, p.sourceInfo.adapterId, p.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || std::wcscmp(source.viewGdiDeviceName, monitor.szDevice) != 0)
            continue;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color{};
        color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof color, p.targetInfo.adapterId, p.targetInfo.id};
        return DisplayConfigGetDeviceInfo(&color.header) == ERROR_SUCCESS ? color.bitsPerColorChannel : 0;
    }
    return 0;
}

bool surface_present2_caps(const Context& ctx, VkSurfaceKHR surface, bool query_wait2, bool& out_id2, bool& out_wait2) {
    out_id2 = false;
    out_wait2 = false;
    if (!ctx.caps().present_id2 || !ctx.vki().vkGetPhysicalDeviceSurfaceCapabilities2KHR) return false;
    auto si = vk_struct<VkPhysicalDeviceSurfaceInfo2KHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR);
    si.surface = surface;
    auto cap_id2 = vk_struct<VkSurfaceCapabilitiesPresentId2KHR>(VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR);
    auto cap_wait2 =
        vk_struct<VkSurfaceCapabilitiesPresentWait2KHR>(VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR);
    auto caps2 = vk_struct<VkSurfaceCapabilities2KHR>(VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR);
    caps2.pNext = &cap_id2;
    if (query_wait2) cap_id2.pNext = &cap_wait2;
    if (ctx.vki().vkGetPhysicalDeviceSurfaceCapabilities2KHR(ctx.physical_device(), &si, &caps2) != VK_SUCCESS)
        return false;
    out_id2 = cap_id2.presentId2Supported == VK_TRUE;
    out_wait2 = out_id2 && query_wait2 && cap_wait2.presentWait2Supported == VK_TRUE;
    return out_id2;
}
}  // namespace

Swapchain::~Swapchain() { shutdown(); }

bool Swapchain::init(Context& ctx, const SwapchainDesc& desc) {
    shutdown();
    ctx_ = &ctx;
    desc_ = desc;
    if (!ctx.presentation_enabled() || !ctx.vki().vkGetPhysicalDeviceSurfaceSupportKHR) {
        log::errorf("rhi", "Swapchain: context was created without presentation");
        return false;
    }
    if (!create_surface(ctx, desc.hinstance, desc.hwnd, surface_)) return false;
    VkBool32 supported = VK_FALSE;
    ctx.vki().vkGetPhysicalDeviceSurfaceSupportKHR(ctx.physical_device(), ctx.graphics().family, surface_, &supported);
    if (!supported) {
        log::errorf("rhi", "graphics queue family cannot present to this surface");
        shutdown();
        return false;
    }
    if (!build(desc.width, desc.height)) {
        shutdown();
        return false;
    }
    return true;
}

// Views can go once the device is idle (only GPU work reads them). The render-finished semaphores
// cannot: vkDeviceWaitIdle does not cover the presentation engine's wait on them. The present fences do
// ([port] presents_finished; docs/DECISIONS.md "Optional Vulkan extensions fall back"). Without them the semaphores are retired and destroyed once every image of the next
// swapchain has been acquired (image_count() successful acquires), by which point the presents of the old
// swapchain have been consumed. Swapchain::shutdown destroys whatever is still retired after a device wait.
void Swapchain::destroy_images() {
    const DeviceFns& fn = ctx_->vkd();
    for (VkImageView v : views_) fn.vkDestroyImageView(ctx_->device(), v, nullptr);
    if (presents_finished()) {
        for (VkSemaphore s : render_finished_) fn.vkDestroySemaphore(ctx_->device(), s, nullptr);
        for (VkFence f : present_fences_) fn.vkDestroyFence(ctx_->device(), f, nullptr);
    } else {
        // Bound the backlog when recreates repeat without acquires (e.g. a drag-resize storm): the
        // oldest retirees are several swapchains old by then.
        if (retired_semaphores_.size() > 32) destroy_retired();
        retired_semaphores_.insert(retired_semaphores_.end(), render_finished_.begin(), render_finished_.end());
        retired_fences_.insert(retired_fences_.end(), present_fences_.begin(), present_fences_.end());
    }
    views_.clear();
    render_finished_.clear();
    present_fences_.clear();
    images_.clear();
}

void Swapchain::destroy_retired() {
    for (VkSemaphore s : retired_semaphores_) ctx_->vkd().vkDestroySemaphore(ctx_->device(), s, nullptr);
    for (VkFence f : retired_fences_) ctx_->vkd().vkDestroyFence(ctx_->device(), f, nullptr);
    retired_semaphores_.clear();
    retired_fences_.clear();
    retire_acquires_left_ = 0;
}

VkFence Swapchain::take_present_fence() {
    const DeviceFns& fn = ctx_->vkd();
    VkDevice dev = ctx_->device();
    // Fences of one swapchain signal in present order, so only the oldest can be free. Polled, never waited for.
    if (!present_fences_.empty() &&
        ctx_->device_loss().note(fn.vkWaitForFences(dev, 1, &present_fences_.front(), VK_TRUE, 0), "vkWaitForFences") == VK_SUCCESS &&
        vk_check(fn.vkResetFences(dev, 1, &present_fences_.front()), "vkResetFences")) {
        const VkFence f = present_fences_.front();
        present_fences_.erase(present_fences_.begin());
        return f;
    }
    auto ci = vk_struct<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    VkFence f = VK_NULL_HANDLE;
    return vk_check(fn.vkCreateFence(dev, &ci, nullptr, &f), "present fence") ? f : VK_NULL_HANDLE;
}

bool Swapchain::presents_finished() {
    if (!ctx_->caps().swapchain_maintenance1) return false;
    if (present_fences_.empty()) return true;
    constexpr uint64_t kTimeoutNs = 1'000'000'000;  // far beyond a few refreshes; retiring stays correct after it
    const VkResult r = ctx_->device_loss().guard_wait("vkWaitForFences", kTimeoutNs, [&](uint64_t ns) {
        return ctx_->vkd().vkWaitForFences(ctx_->device(), static_cast<uint32_t>(present_fences_.size()), present_fences_.data(), VK_TRUE, ns);
    });
    if (r == VK_TIMEOUT) log::warnf("rhi", "presents of the replaced swapchain did not finish in time; its semaphores are retired");
    return r == VK_SUCCESS;
}

void Swapchain::shutdown() {
    if (!ctx_) return;
    ctx_->wait_idle();
    release_exclusive();
    Context* ctx = nullptr;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    {
        std::unique_lock<std::shared_mutex> lock(swapchain_mu_);
        destroy_images();
        destroy_retired();
        if (swapchain_) ctx_->vkd().vkDestroySwapchainKHR(ctx_->device(), swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
        present_id2_active_ = false;
        present_wait2_active_ = false;
        next_present_id_ = 1;
        ++generation_;
        ctx = ctx_;
        surface = surface_;
        surface_ = VK_NULL_HANDLE;
        ctx_ = nullptr;
    }
    if (surface) ctx->vki().vkDestroySurfaceKHR(ctx->instance(), surface, nullptr);
}

void Swapchain::set_present_mode(PresentMode mode) { desc_.mode = mode; }

void Swapchain::set_exclusive_fullscreen(bool on) { desc_.exclusive_fullscreen = on; }

VkSurfaceFormatKHR pick_surface_format(std::span<const VkSurfaceFormatKHR> offered, uint32_t monitor_bits) {
    for (const VkFormat want : kSwapchainFormats) {
        if (want == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && monitor_bits != 0 && monitor_bits < 10) continue;
        for (const VkSurfaceFormatKHR& f : offered)
            if (f.format == want && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return f;
    }
    return offered[0];
}

bool Swapchain::exclusive_supported() const {
    if (!ctx_->caps().full_screen_exclusive) return false;
    ExclusiveChain chain(desc_.hwnd);
    auto si = vk_struct<VkPhysicalDeviceSurfaceInfo2KHR>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR);
    si.surface = surface_;
    si.pNext = &chain.info;
    auto fse = vk_struct<VkSurfaceCapabilitiesFullScreenExclusiveEXT>(VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT);
    auto caps = vk_struct<VkSurfaceCapabilities2KHR>(VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR);
    caps.pNext = &fse;
    if (ctx_->vki().vkGetPhysicalDeviceSurfaceCapabilities2KHR(ctx_->physical_device(), &si, &caps) != VK_SUCCESS) return false;
    return fse.fullScreenExclusiveSupported == VK_TRUE;
}

bool Swapchain::acquire_exclusive() {
    if (!swapchain_ || !exclusive_built_) return false;
    if (exclusive_held_) return true;
    auto acquire = reinterpret_cast<PFN_vkAcquireFullScreenExclusiveModeEXT>(ctx_->vkd().vkAcquireFullScreenExclusiveModeEXT);
    const VkResult r = acquire(ctx_->device(), swapchain_);
    exclusive_held_ = r == VK_SUCCESS;
    log::infof("rhi", "exclusive full screen %s (%s)", exclusive_held_ ? "acquired" : "not acquired", vk_result_name(r));
    return exclusive_held_;
}

void Swapchain::release_exclusive() {
    if (swapchain_ && exclusive_held_) {
        auto release = reinterpret_cast<PFN_vkReleaseFullScreenExclusiveModeEXT>(ctx_->vkd().vkReleaseFullScreenExclusiveModeEXT);
        release(ctx_->device(), swapchain_);
    }
    exclusive_held_ = false;
}

bool Swapchain::supports(PresentMode mode) const {
    const VkPresentModeKHR m = mode == PresentMode::Mailbox ? VK_PRESENT_MODE_MAILBOX_KHR
                             : mode == PresentMode::Immediate ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_FIFO_KHR;
    return m == VK_PRESENT_MODE_FIFO_KHR || std::find(surface_modes_.begin(), surface_modes_.end(), m) != surface_modes_.end();
}

bool Swapchain::recreate(uint32_t width, uint32_t height) {
    if (!ctx_ || !surface_) return false;
    ctx_->wait_idle();
    return build(width, height);
}

bool Swapchain::build(uint32_t width, uint32_t height) {
    const InstanceFns& vi = ctx_->vki();
    const DeviceFns& fn = ctx_->vkd();
    VkPhysicalDevice pd = ctx_->physical_device();
    VkDevice dev = ctx_->device();

    VkSurfaceCapabilitiesKHR caps{};
    if (!vk_check(vi.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface_, &caps), "surface capabilities"))
        return false;
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu) {
        ext.width = std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width);
        ext.height = std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    release_exclusive();  // held by the swapchain about to be replaced
    if (ext.width == 0 || ext.height == 0) {  // minimized: drop the swapchain until restored
        exclusive_built_ = false;
        std::unique_lock<std::shared_mutex> lock(swapchain_mu_);
        destroy_images();
        if (swapchain_) fn.vkDestroySwapchainKHR(dev, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
        present_id2_active_ = false;
        present_wait2_active_ = false;
        next_present_id_ = 1;
        ++generation_;
        extent_ = {0, 0};
        return true;
    }

    uint32_t n = 0;
    vi.vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vi.vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface_, &n, formats.data());
    formats.resize(n);
    if (formats.empty()) return false;
    const VkSurfaceFormatKHR chosen = pick_surface_format(formats, monitor_bits(desc_.hwnd));

    n = 0;
    vi.vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface_, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vi.vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface_, &n, modes.data());
    modes.resize(n);
    surface_modes_ = modes;
    auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (desc_.mode == PresentMode::Immediate && has(VK_PRESENT_MODE_IMMEDIATE_KHR)) mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    else if (desc_.mode != PresentMode::Fifo && has(VK_PRESENT_MODE_MAILBOX_KHR)) mode = VK_PRESENT_MODE_MAILBOX_KHR;

    uint32_t count = std::max(desc_.min_images, caps.minImageCount);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);

    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // TRANSFER_SRC: StretchRect-style copies of the back buffer into SceneTexture etc.
    if (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    else log::warnf("rhi", "swapchain images cannot be a transfer source; back-buffer copies unavailable");
    usage_ = usage;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha)) {
        for (uint32_t b = 1; b <= VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR; b <<= 1)
            if (caps.supportedCompositeAlpha & b) {
                alpha = static_cast<VkCompositeAlphaFlagBitsKHR>(b);
                break;
            }
    }

    auto ci = vk_struct<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    ci.surface = surface_;
    ci.minImageCount = count;
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = usage;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                          ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                          : caps.currentTransform;
    ci.compositeAlpha = alpha;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = swapchain_;
    bool id2_active = false;
    bool wait2_active = false;
    surface_present2_caps(*ctx_, surface_, ctx_->caps().present_wait2, id2_active, wait2_active);
    if (id2_active) ci.flags |= VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR;
    if (wait2_active) ci.flags |= VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR;
    const ExclusiveChain chain(desc_.hwnd);
    const bool exclusive = desc_.exclusive_fullscreen && exclusive_supported();
    if (exclusive) ci.pNext = &chain.info;
    VkSwapchainKHR fresh = VK_NULL_HANDLE;
    const VkResult r = ctx_->device_loss().note(fn.vkCreateSwapchainKHR(dev, &ci, nullptr, &fresh), "vkCreateSwapchainKHR");
    {
        std::unique_lock<std::shared_mutex> lock(swapchain_mu_);
        destroy_images();
        if (swapchain_) fn.vkDestroySwapchainKHR(dev, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
        present_id2_active_ = false;
        present_wait2_active_ = false;
        next_present_id_ = 1;
        ++generation_;
    }
    if (!vk_check(r, "vkCreateSwapchainKHR")) {
        extent_ = {0, 0};
        return false;
    }

    // Build the per-image objects aside and commit only when all exist, so a failure never leaves a
    // valid swapchain with short views_/render_finished_ (image(i)/view(i)/present index them).
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkSemaphore> sems;
    bool ok = vk_check(fn.vkGetSwapchainImagesKHR(dev, fresh, &n, nullptr), "vkGetSwapchainImagesKHR") && n > 0;
    if (ok) {
        images.resize(n);
        ok = vk_check(fn.vkGetSwapchainImagesKHR(dev, fresh, &n, images.data()), "vkGetSwapchainImagesKHR");
        images.resize(n);
    }
    for (uint32_t i = 0; ok && i < n; ++i) {
        auto vci = vk_struct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        vci.image = images[i];
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = chosen.format;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView v = VK_NULL_HANDLE;
        ok = vk_check(fn.vkCreateImageView(dev, &vci, nullptr, &v), "swapchain view");
        if (!ok) break;
        views.push_back(v);
        ctx_->set_name(VK_OBJECT_TYPE_IMAGE, reinterpret_cast<uint64_t>(images[i]), "swapchain");
        ctx_->set_name(VK_OBJECT_TYPE_IMAGE_VIEW, reinterpret_cast<uint64_t>(v), "swapchain");
        auto sci = vk_struct<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        VkSemaphore s = VK_NULL_HANDLE;
        ok = vk_check(fn.vkCreateSemaphore(dev, &sci, nullptr, &s), "render-finished semaphore");
        if (ok) sems.push_back(s);
    }
    if (!ok) {  // roll back: nothing of the new swapchain was presented, so all of it can go now
        for (VkImageView v : views) fn.vkDestroyImageView(dev, v, nullptr);
        for (VkSemaphore s : sems) fn.vkDestroySemaphore(dev, s, nullptr);
        fn.vkDestroySwapchainKHR(dev, fresh, nullptr);
        extent_ = {0, 0};
        return false;
    }
    {
        std::unique_lock<std::shared_mutex> lock(swapchain_mu_);
        swapchain_ = fresh;
        present_id2_active_ = id2_active;
        present_wait2_active_ = wait2_active;
        next_present_id_ = 1;
    }
    exclusive_built_ = exclusive;
    format_ = chosen.format;
    extent_ = ext;
    present_mode_ = mode;
    images_ = std::move(images);
    views_ = std::move(views);
    render_finished_ = std::move(sems);
    if (!retired_semaphores_.empty()) retire_acquires_left_ = n;
    log::debugf("rhi", "swapchain %ux%u, %u images, present mode %d%s%s", ext.width, ext.height, n, static_cast<int>(mode),
                exclusive ? ", exclusive full screen" : "",
                wait2_active ? ", present_wait2" : (id2_active ? ", present_id2" : ""));
    if (exclusive) acquire_exclusive();
    return true;
}

SwapchainStatus Swapchain::acquire(VkSemaphore signal, uint32_t& image_index, uint64_t timeout_ns) {
    if (!swapchain_) return SwapchainStatus::Minimized;
    DeviceLoss& loss = ctx_->device_loss();
    if (loss.fails(DeviceOp::Acquire, "vkAcquireNextImageKHR")) return SwapchainStatus::DeviceLost;
    const VkResult r = loss.note(
        ctx_->vkd().vkAcquireNextImageKHR(ctx_->device(), swapchain_, timeout_ns, signal, VK_NULL_HANDLE, &image_index),
        "vkAcquireNextImageKHR");
    if ((r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) && retire_acquires_left_ && --retire_acquires_left_ == 0)
        destroy_retired();  // every image of this swapchain was acquired since the old one retired
    switch (r) {
        case VK_SUCCESS: return SwapchainStatus::Ok;
        case VK_SUBOPTIMAL_KHR: return SwapchainStatus::Suboptimal;
        case VK_ERROR_OUT_OF_DATE_KHR: return SwapchainStatus::OutOfDate;
        case VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT: exclusive_held_ = false; return SwapchainStatus::OutOfDate;  // recreate re-acquires
        case VK_ERROR_DEVICE_LOST: return SwapchainStatus::DeviceLost;
        default: vk_check(r, "vkAcquireNextImageKHR"); return SwapchainStatus::Error;
    }
}

SwapchainStatus Swapchain::present(uint32_t image_index, uint64_t* out_present_id) {
    if (out_present_id) *out_present_id = 0;
    if (!swapchain_) return SwapchainStatus::Minimized;
    auto pi = vk_struct<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &render_finished_[image_index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &image_index;
    uint64_t pid = 0;
    VkPresentId2KHR pid_info{};
    if (present_id2_active_) {
        pid = next_present_id_++;
        pid_info = vk_struct<VkPresentId2KHR>(VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR);
        pid_info.swapchainCount = 1;
        pid_info.pPresentIds = &pid;
        pi.pNext = &pid_info;
    }
    VkFence fence = VK_NULL_HANDLE;
    auto fence_info = vk_struct<VkSwapchainPresentFenceInfoEXT>(VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT);
    if (ctx_->caps().swapchain_maintenance1) {
        fence = take_present_fence();
        if (!fence) return ctx_->device_lost() ? SwapchainStatus::DeviceLost : SwapchainStatus::Error;
        fence_info.swapchainCount = 1;
        fence_info.pFences = &fence;
        fence_info.pNext = pi.pNext;
        pi.pNext = &fence_info;
    }
    DeviceLoss& loss = ctx_->device_loss();
    VkResult r = VK_ERROR_DEVICE_LOST;
    {
        const Queue& q = ctx_->graphics();
        std::lock_guard<std::mutex> lock(*q.mutex);
        if (!loss.fails(DeviceOp::Present, "vkQueuePresentKHR"))
            r = loss.note(ctx_->vkd().vkQueuePresentKHR(q.handle, &pi), "vkQueuePresentKHR");
    }
    if (fence) {
        // These errors still queue the present, so the fence signals. After any other nothing will signal it.
        const bool queued = r >= 0 || r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR ||
                            r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
        if (queued) present_fences_.push_back(fence);
        else ctx_->vkd().vkDestroyFence(ctx_->device(), fence, nullptr);
    }
    switch (r) {
        case VK_SUCCESS:
            if (out_present_id && present_id2_active_) *out_present_id = pid;
            return SwapchainStatus::Ok;
        case VK_SUBOPTIMAL_KHR:
            if (out_present_id && present_id2_active_) *out_present_id = pid;
            return SwapchainStatus::Suboptimal;
        case VK_ERROR_OUT_OF_DATE_KHR: return SwapchainStatus::OutOfDate;
        case VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT: exclusive_held_ = false; return SwapchainStatus::OutOfDate;
        case VK_ERROR_DEVICE_LOST: return SwapchainStatus::DeviceLost;
        default: vk_check(r, "vkQueuePresentKHR"); return SwapchainStatus::Error;
    }
}

VkResult Swapchain::wait_for_present2(uint64_t expected_generation, uint64_t present_id, uint64_t timeout_ns) const {
    std::shared_lock<std::shared_mutex> lock(swapchain_mu_);
    if (!ctx_ || !swapchain_ || !present_wait2_active_ || expected_generation != generation_ || present_id == 0)
        return VK_ERROR_OUT_OF_DATE_KHR;
    auto info = vk_struct<VkPresentWait2InfoKHR>(VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR);
    info.presentId = present_id;
    return ctx_->device_loss().guard_wait("vkWaitForPresent2KHR", timeout_ns, [&](uint64_t ns) {
        info.timeout = ns;
        return ctx_->vkd().vkWaitForPresent2KHR(ctx_->device(), swapchain_, &info);
    });
}

}  // namespace alamo::rhi
