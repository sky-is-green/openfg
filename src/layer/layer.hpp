/* SPDX-License-Identifier: MIT */

#pragma once

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Device-level entry points collected by the layer bootstrap.
struct LayerDeviceFns {
    VkDevice device{};
    VkPhysicalDevice physdev{};
    VkInstance instance{};
    uint32_t queueFamily{};

    PFN_vkGetDeviceProcAddr gdpa{};
    PFN_vkGetPhysicalDeviceProperties2 getPhysDevProperties2{};
    PFN_vkEnumerateDeviceExtensionProperties enumerateDeviceExtensions{};
    PFN_vkGetPhysicalDeviceMemoryProperties getPhysDevMemoryProperties{};
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getQueueFamilyProperties{};
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR getSurfaceSupport{};
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR getSurfaceCapabilities{};
    PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR getSurfaceCapabilities2{};
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR getSurfacePresentModes{};

    PFN_vkCreateSwapchainKHR createSwapchain{};
    PFN_vkDestroySwapchainKHR destroySwapchain{};
    PFN_vkSetHdrMetadataEXT setHdrMetadata{};
    PFN_vkQueuePresentKHR queuePresent{};
    PFN_vkWaitForPresentKHR waitForPresent{};
    PFN_vkGetDeviceQueue getDeviceQueue{};
    PFN_vkGetDeviceQueue2 getDeviceQueue2{};
    PFN_vkWaitForPresent2KHR waitForPresent2{};
    PFN_vkSetSwapchainPresentTimingQueueSizeEXT setSwapchainPresentTimingQueueSize{};
    PFN_vkGetSwapchainTimingPropertiesEXT getSwapchainTimingProperties{};
    PFN_vkGetSwapchainTimeDomainPropertiesEXT getSwapchainTimeDomainProperties{};
    PFN_vkGetPastPresentationTimingEXT getPastPresentationTiming{};
    PFN_vkGetCalibratedTimestampsKHR getCalibratedTimestamps{};
    /// Stamps the loader dispatch pointer on queues and command buffers
    /// created by the layer below the loader's trampoline. Without it,
    /// layers lower in the chain (for example Khronos validation) cannot
    /// route calls made with those handles.
    PFN_vkSetDeviceLoaderData setLoaderData{};
    PFN_vkGetSwapchainImagesKHR getSwapchainImages{};
    PFN_vkAcquireNextImageKHR acquireNextImage{};
    PFN_vkAcquireNextImage2KHR acquireNextImage2{};
    PFN_vkGetSemaphoreCounterValue getSemaphoreCounterValue{};
    PFN_vkWaitSemaphores waitSemaphores{};

    PFN_vkQueueSubmit queueSubmit{};
    PFN_vkQueueSubmit2 queueSubmit2{};
    PFN_vkQueueSubmit2KHR queueSubmit2KHR{};
    PFN_vkQueueWaitIdle queueWaitIdle{};
    PFN_vkCreateCommandPool createCommandPool{};
    PFN_vkDestroyCommandPool destroyCommandPool{};
    PFN_vkAllocateCommandBuffers allocateCommandBuffers{};
    PFN_vkResetCommandBuffer resetCommandBuffer{};
    PFN_vkBeginCommandBuffer beginCommandBuffer{};
    PFN_vkEndCommandBuffer endCommandBuffer{};
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier{};
    PFN_vkCmdBlitImage cmdBlitImage{};

    PFN_vkCreateSemaphore createSemaphore{};
    PFN_vkDestroySemaphore destroySemaphore{};
    PFN_vkImportSemaphoreFdKHR importSemaphoreFd{};
    PFN_vkCreateFence createFence{};
    PFN_vkDestroyFence destroyFence{};
    PFN_vkWaitForFences waitForFences{};
    PFN_vkGetFenceStatus getFenceStatus{};
    PFN_vkResetFences resetFences{};
    PFN_vkDeviceWaitIdle deviceWaitIdle{};

    PFN_vkCreateImage createImage{};
    PFN_vkDestroyImage destroyImage{};
    PFN_vkGetImageMemoryRequirements getImageMemoryRequirements{};
    PFN_vkGetMemoryFdKHR getMemoryFd{};
    PFN_vkGetMemoryFdPropertiesKHR getMemoryFdProperties{};
    PFN_vkAllocateMemory allocateMemory{};
    PFN_vkFreeMemory freeMemory{};
    PFN_vkBindImageMemory bindImageMemory{};

    bool externalMemoryFd{};
    bool externalSemaphoreFd{};
    bool externalDmaBuf{};
    bool presentId{};
    bool presentTimingExt{};
    bool presentWait2{};
    bool timelineSemaphore{};
};

namespace openfg_layer {

struct SwapchainInfo {
    VkDevice device{};
    VkSwapchainKHR swapchain{};
    VkFormat format{VK_FORMAT_UNDEFINED};
    VkColorSpaceKHR colorSpace{VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    VkPresentModeKHR presentMode{VK_PRESENT_MODE_FIFO_KHR};
    /// Last VkHdrMetadataEXT values, in nits, when the application set them.
    bool hasHdrMetadata{};
    float minLuminance{};
    float maxLuminance{};
    VkExtent2D extent{};
    uint32_t queueFamily{UINT32_MAX};
    std::vector<VkImage> images;
    /// Current display refresh, when max_presented_fps or fill_fps asks for
    /// auto.
    double displayRefresh{};
    std::string displayConnector;
    /// Read-only DRM VRR state from the selected connector/CRTC.
    bool vrrCapable{};
    bool vrrEnabled{};
    std::string displayCard;
    uint32_t displayConnectorId{};
    uint32_t displayCrtcId{};
    /// VK_EXT_present_timing state for this swapchain.
    bool presentTiming{};
    bool presentWait2{};
    VkTimeDomainKHR timingDomain{VK_TIME_DOMAIN_MAX_ENUM_KHR};
    uint64_t timingDomainId{};
    VkPresentStageFlagsEXT timingStages{};
};

bool enabled();
bool debug();
unsigned multiplier();
bool crossGpu();
bool presentTiming();
std::string extraSwapchainImages();
std::string presentMode();
bool pacedPresentRequested();

/// Serializes queue/swapchain host calls between the application and the
/// experimental paced-present worker. A no-op when paced presentation is off.
std::mutex& forwardQueueMutex();

class OptionalQueueLock {
public:
    OptionalQueueLock();
    ~OptionalQueueLock();
    OptionalQueueLock(const OptionalQueueLock&) = delete;
    OptionalQueueLock& operator=(const OptionalQueueLock&) = delete;

private:
    std::unique_lock<std::mutex> m_lock;
};

/// Wait for any deferred real-frame presents on the device's swapchains.
void drainDevicePacing(VkDevice device);

/// A hidden swapchain image the application's acquire path had to hand to
/// the layer, paired with the semaphore that signals when it is ready.
struct ReservedImage {
    uint32_t index{};
    VkSemaphore acquireSemaphore{};
};

/// Take a reserved image acquired during an application acquire, if one is
/// waiting. Used by frame generation in preference to a fresh zero-timeout
/// acquire so hidden images never get stranded.
bool takeReservedImage(VkSwapchainKHR swapchain, ReservedImage& out);

void addSwapchain(const LayerDeviceFns& fns, const SwapchainInfo& info);
void setSwapchainHdrMetadata(
    VkSwapchainKHR swapchain,
    const VkHdrMetadataEXT& metadata
);
void removeSwapchain(VkDevice device, VkSwapchainKHR swapchain);
void destroyDevice(VkDevice device);

VkResult present(
    const LayerDeviceFns& fns,
    VkQueue queue,
    uint32_t queueFamily,
    const VkPresentInfoKHR* presentInfo,
    PFN_vkQueuePresentKHR nextPresent
);

}
