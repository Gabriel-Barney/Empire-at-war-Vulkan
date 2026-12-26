// Vulkan include + hand-written function-pointer tables (no volk). The engine is built with
// VK_NO_PROTOTYPES (target alamo_vulkan_headers), so every call goes through one of these tables:
//   GlobalFns   - loaded with vkGetInstanceProcAddr(nullptr, ...)
//   InstanceFns - loaded with vkGetInstanceProcAddr(instance, ...)
//   DeviceFns   - loaded with vkGetDeviceProcAddr(device, ...)
// Members keep the Vulkan names (fn.vkCmdDraw(...)) so code reads like plain Vulkan.
// Add an entry to the X-list when a new function is needed. Platform (Win32) entry points are
// stored as PFN_vkVoidFunction and cast in the platform .cpp so this header stays platform-free.
#pragma once
#include <vulkan/vulkan_core.h>

#include <cstdint>

// Bundled Vulkan-Headers (SDK 1.3.296.0) predate VK_KHR_present_id2 and VK_KHR_present_wait2.
#ifndef VK_KHR_present_id2
#define VK_KHR_present_id2 1
#define VK_KHR_PRESENT_ID_2_EXTENSION_NAME "VK_KHR_present_id2"

constexpr VkStructureType VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR =
    static_cast<VkStructureType>(1000479000);
constexpr VkStructureType VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR = static_cast<VkStructureType>(1000479001);
constexpr VkStructureType VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR =
    static_cast<VkStructureType>(1000479002);
constexpr VkSwapchainCreateFlagBitsKHR VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR =
    static_cast<VkSwapchainCreateFlagBitsKHR>(0x00000040);

struct VkSurfaceCapabilitiesPresentId2KHR {
    VkStructureType sType;
    void* pNext;
    VkBool32 presentId2Supported;
};

struct VkPresentId2KHR {
    VkStructureType sType;
    const void* pNext;
    uint32_t swapchainCount;
    const uint64_t* pPresentIds;
};

struct VkPhysicalDevicePresentId2FeaturesKHR {
    VkStructureType sType;
    void* pNext;
    VkBool32 presentId2;
};
#endif

#ifndef VK_KHR_present_wait2
#define VK_KHR_present_wait2 1
#define VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME "VK_KHR_present_wait2"

constexpr VkStructureType VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR =
    static_cast<VkStructureType>(1000480000);
constexpr VkStructureType VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR =
    static_cast<VkStructureType>(1000480001);
constexpr VkStructureType VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR = static_cast<VkStructureType>(1000480002);
constexpr VkSwapchainCreateFlagBitsKHR VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR =
    static_cast<VkSwapchainCreateFlagBitsKHR>(0x00000080);

struct VkSurfaceCapabilitiesPresentWait2KHR {
    VkStructureType sType;
    void* pNext;
    VkBool32 presentWait2Supported;
};

struct VkPhysicalDevicePresentWait2FeaturesKHR {
    VkStructureType sType;
    void* pNext;
    VkBool32 presentWait2;
};

struct VkPresentWait2InfoKHR {
    VkStructureType sType;
    const void* pNext;
    uint64_t presentId;
    uint64_t timeout;
};

using PFN_vkWaitForPresent2KHR = VkResult(VKAPI_PTR*)(VkDevice, VkSwapchainKHR, const VkPresentWait2InfoKHR*);
#endif

// VK_EXT_surface_maintenance1 / VK_EXT_swapchain_maintenance1 as promoted after the bundled headers: the same structs and
// sType values under new extension names (the EXT ones are in vulkan_core.h).
#ifndef VK_KHR_surface_maintenance1
#define VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME "VK_KHR_surface_maintenance1"
#endif
#ifndef VK_KHR_swapchain_maintenance1
#define VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME "VK_KHR_swapchain_maintenance1"
#endif

// Always present in a 1.3 loader.
#define ALAMO_VK_GLOBAL_FUNCS(X)              \
    X(vkCreateInstance)                       \
    X(vkEnumerateInstanceExtensionProperties) \
    X(vkEnumerateInstanceLayerProperties)     \
    X(vkEnumerateInstanceVersion)

#define ALAMO_VK_INSTANCE_FUNCS(X)                  \
    X(vkDestroyInstance)                            \
    X(vkEnumeratePhysicalDevices)                   \
    X(vkGetPhysicalDeviceProperties)                \
    X(vkGetPhysicalDeviceProperties2)               \
    X(vkGetPhysicalDeviceFeatures2)                 \
    X(vkGetPhysicalDeviceQueueFamilyProperties)     \
    X(vkGetPhysicalDeviceMemoryProperties)          \
    X(vkGetPhysicalDeviceMemoryProperties2)         \
    X(vkGetPhysicalDeviceFormatProperties)          \
    X(vkEnumerateDeviceExtensionProperties)         \
    X(vkCreateDevice)                               \
    X(vkGetDeviceProcAddr)

// Extension entry points: may be null (surface/debug-utils not enabled).
#define ALAMO_VK_INSTANCE_OPT_FUNCS(X)              \
    X(vkDestroySurfaceKHR)                          \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)         \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)    \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)         \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)        X(vkGetPhysicalDeviceSurfaceCapabilities2KHR)   \
    X(vkCreateDebugUtilsMessengerEXT)               \
    X(vkDestroyDebugUtilsMessengerEXT)              \
    X(vkSetDebugUtilsObjectNameEXT)                 \
    X(vkCmdBeginDebugUtilsLabelEXT)                 \
    X(vkCmdEndDebugUtilsLabelEXT)

#define ALAMO_VK_DEVICE_FUNCS(X)          \
    X(vkDestroyDevice)                    \
    X(vkGetDeviceQueue)                   \
    X(vkDeviceWaitIdle)                   \
    X(vkQueueSubmit2)                     \
    X(vkQueueWaitIdle)                    \
    X(vkCreateBuffer)                     \
    X(vkGetBufferMemoryRequirements)      \
    X(vkBindBufferMemory)                 \
    X(vkGetImageMemoryRequirements)       \
    X(vkBindImageMemory)                  \
    X(vkDestroyBuffer)                    \
    X(vkCreateImage)                      \
    X(vkDestroyImage)                     \
    X(vkCreateImageView)                  \
    X(vkDestroyImageView)                 \
    X(vkCreateSampler)                    \
    X(vkDestroySampler)                   \
    X(vkCreateShaderModule)               \
    X(vkDestroyShaderModule)              \
    X(vkCreatePipelineCache)              \
    X(vkDestroyPipelineCache)             \
    X(vkGetPipelineCacheData)             \
    X(vkCreateGraphicsPipelines)          \
    X(vkCreateComputePipelines)           \
    X(vkDestroyPipeline)                  \
    X(vkCreatePipelineLayout)             \
    X(vkDestroyPipelineLayout)            \
    X(vkCreateDescriptorSetLayout)        \
    X(vkDestroyDescriptorSetLayout)       \
    X(vkCreateDescriptorPool)             \
    X(vkDestroyDescriptorPool)            \
    X(vkResetDescriptorPool)              \
    X(vkAllocateDescriptorSets)           \
    X(vkUpdateDescriptorSets)             \
    X(vkCreateCommandPool)                \
    X(vkDestroyCommandPool)               \
    X(vkResetCommandPool)                 \
    X(vkAllocateCommandBuffers)           \
    X(vkFreeCommandBuffers)               \
    X(vkBeginCommandBuffer)               \
    X(vkEndCommandBuffer)                 \
    X(vkCreateSemaphore)                  \
    X(vkDestroySemaphore)                 \
    X(vkWaitSemaphores)                   \
    X(vkGetSemaphoreCounterValue)         \
    X(vkSignalSemaphore)                  \
    X(vkCreateFence)                      \
    X(vkDestroyFence)                     \
    X(vkWaitForFences)                    \
    X(vkResetFences)                      \
    X(vkCmdPipelineBarrier2)              \
    X(vkCmdBeginRendering)                \
    X(vkCmdEndRendering)                  \
    X(vkCmdBindPipeline)                  \
    X(vkCmdBindDescriptorSets)            \
    X(vkCmdBindVertexBuffers)             \
    X(vkCmdBindIndexBuffer)               \
    X(vkCmdPushConstants)                 \
    X(vkCmdSetViewport)                   \
    X(vkCmdSetScissor)                    \
    X(vkCmdSetStencilReference)           \
    X(vkCmdSetStencilCompareMask)         \
    X(vkCmdSetStencilWriteMask)           \
    X(vkCmdSetBlendConstants)             \
    X(vkCmdSetDepthBias)                  \
    X(vkCmdDraw)                          \
    X(vkCmdDrawIndirect)                  \
    X(vkCmdDrawIndexed)                   \
    X(vkCmdDispatch)                      \
    X(vkCmdExecuteCommands)               \
    X(vkCmdCopyBuffer)                    \
    X(vkCmdFillBuffer)                    \
    X(vkCreateEvent)                      \
    X(vkDestroyEvent)                     \
    X(vkSetEvent)                         \
    X(vkCmdWaitEvents)                    \
    X(vkCmdCopyBufferToImage)             \
    X(vkCmdCopyImageToBuffer)             \
    X(vkCmdClearColorImage)               \
    X(vkCmdBlitImage)                     \
    X(vkCmdBlitImage2)                    \
    X(vkCmdCopyImage2)                    \
    X(vkCmdSetStencilOp)                  \
    X(vkCreateQueryPool)                  \
    X(vkDestroyQueryPool)                 \
    X(vkCmdResetQueryPool)                \
    X(vkResetQueryPool)                   \
    X(vkCmdWriteTimestamp2)               \
    X(vkGetQueryPoolResults)

// Null when the extension is not enabled: VK_KHR_swapchain (presentation), VK_AMD_buffer_marker, VK_EXT_device_fault,
// VK_EXT_depth_bias_control.
#define ALAMO_VK_DEVICE_OPT_FUNCS(X) \
    X(vkCreateSwapchainKHR)          \
    X(vkDestroySwapchainKHR)         \
    X(vkGetSwapchainImagesKHR)       \
    X(vkAcquireNextImageKHR)         \
    X(vkQueuePresentKHR)             \
    X(vkCmdWriteBufferMarkerAMD)     \
    X(vkGetDeviceFaultInfoEXT)       \
    X(vkCmdSetDepthBias2EXT)

namespace alamo::rhi {

#define ALAMO_VK_DECLARE_MEMBER(name) PFN_##name name = nullptr;

struct GlobalFns {
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
    ALAMO_VK_GLOBAL_FUNCS(ALAMO_VK_DECLARE_MEMBER)
};

struct InstanceFns {
    ALAMO_VK_INSTANCE_FUNCS(ALAMO_VK_DECLARE_MEMBER)
    ALAMO_VK_INSTANCE_OPT_FUNCS(ALAMO_VK_DECLARE_MEMBER)
    // Win32 (cast to the real PFN in the platform code). Null elsewhere / when not enabled.
    PFN_vkVoidFunction vkCreateWin32SurfaceKHR = nullptr;
    PFN_vkVoidFunction vkGetPhysicalDeviceWin32PresentationSupportKHR = nullptr;
};

struct DeviceFns {
    ALAMO_VK_DEVICE_FUNCS(ALAMO_VK_DECLARE_MEMBER)
    ALAMO_VK_DEVICE_OPT_FUNCS(ALAMO_VK_DECLARE_MEMBER)
    // VK_EXT_full_screen_exclusive (Win32; cast in swapchain.cpp). Null when the extension is not enabled.
    PFN_vkVoidFunction vkAcquireFullScreenExclusiveModeEXT = nullptr;
    PFN_vkVoidFunction vkReleaseFullScreenExclusiveModeEXT = nullptr;
    PFN_vkWaitForPresent2KHR vkWaitForPresent2KHR = nullptr;
};

#undef ALAMO_VK_DECLARE_MEMBER

// "VK_ERROR_OUT_OF_DATE_KHR" etc. Unknown codes return "VkResult(<n>)" from a static buffer.
const char* vk_result_name(VkResult r);

// Logs "<what> failed: <result>" on channel "rhi" when r < 0. Returns r >= 0.
bool vk_check(VkResult r, const char* what);

// Zero-initialised Vulkan struct with sType set (avoids partial aggregate init).
template <class T>
inline T vk_struct(VkStructureType type) {
    T v{};
    v.sType = type;
    return v;
}

inline constexpr uint64_t align_up(uint64_t v, uint64_t a) { return a ? (v + a - 1) / a * a : v; }

}  // namespace alamo::rhi
