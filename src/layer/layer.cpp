/* SPDX-License-Identifier: MIT */

// Vulkan layer bootstrap for openfg.
//
// Loader interface and instance/device/swapchain/present hooks. Frame
// generation itself lives in fg.cpp; this file only records what the hooks
// need and forwards the rest to the next layer/driver.

#include "layer.hpp"
#include "present_mode.hpp"

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

    struct InstanceData {
        VkInstance instance{};
        PFN_vkGetInstanceProcAddr gipa{};
        PFN_vkGetDeviceProcAddr gdpa{};
        PFN_vkCreateDevice createDevice{};
        PFN_vkDestroyInstance destroyInstance{};
        bool surfaceCapabilities2{};
    };

    struct DeviceData {
        LayerDeviceFns fns{};
    };

    constexpr size_t kHiddenProbeCount = 8;

    // sRGB swapchains on some native Vulkan games (Path of Exile 2) crash
    // when their image count changes. For those we still reserve extra
    // swapchain images, but hide them from the application: vkGetSwapchainImages
    // exposes only the original count, and vkAcquireNextImage routes hidden
    // indices either into the layer's reserved-image pool or through a
    // temporary semaphore so the application's image index and sync objects
    // stay unchanged.
    struct HiddenProbe {
        VkSemaphore semaphore{};
        VkCommandBuffer cmd{};
        uint64_t timelineValue{};
        bool busy{};
    };

    struct HiddenSwapchain {
        LayerDeviceFns fns{};
        VkSwapchainKHR swapchain{};
        VkQueue queue{};
        uint32_t queueFamily{UINT32_MAX};
        uint32_t visibleCount{};
        std::vector<VkImage> images;
        VkCommandPool pool{};
        VkSemaphore timeline{};
        uint64_t timelineValue{};
        std::vector<HiddenProbe> probes;
        std::vector<VkSemaphore> hiddenAcquire;
        std::vector<bool> hiddenHeld;
    };

    std::unordered_map<VkSwapchainKHR, std::shared_ptr<HiddenSwapchain>> g_hidden;

    void destroyHiddenResources(HiddenSwapchain& hidden) {
        const auto& fns = hidden.fns;
        if (fns.destroySemaphore) {
            for (auto& probe : hidden.probes) {
                if (probe.semaphore)
                    fns.destroySemaphore(fns.device, probe.semaphore, nullptr);
                probe.semaphore = VK_NULL_HANDLE;
            }
            for (VkSemaphore semaphore : hidden.hiddenAcquire) {
                if (semaphore)
                    fns.destroySemaphore(fns.device, semaphore, nullptr);
            }
            hidden.hiddenAcquire.clear();
            if (hidden.timeline) {
                fns.destroySemaphore(fns.device, hidden.timeline, nullptr);
                hidden.timeline = VK_NULL_HANDLE;
            }
        }
        if (fns.destroyCommandPool && hidden.pool) {
            fns.destroyCommandPool(fns.device, hidden.pool, nullptr);
            hidden.pool = VK_NULL_HANDLE;
        }
    }

    bool prepareHiddenSwapchain(
        HiddenSwapchain& hidden,
        const LayerDeviceFns& fns,
        VkQueue queue,
        uint32_t queueFamily,
        size_t hiddenSemaphoreCount
    ) {
        hidden.fns = fns;
        hidden.queue = queue;
        hidden.queueFamily = queueFamily;
        if (!queue || queueFamily == UINT32_MAX || !fns.timelineSemaphore ||
            !fns.getSemaphoreCounterValue || !fns.waitSemaphores ||
            !fns.queueSubmit || !fns.createSemaphore || !fns.destroySemaphore ||
            !fns.createCommandPool || !fns.destroyCommandPool ||
            !fns.allocateCommandBuffers || !fns.beginCommandBuffer ||
            !fns.endCommandBuffer || !fns.setLoaderData)
            return false;

        VkSemaphoreTypeCreateInfo type{};
        type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        type.initialValue = 0;
        VkSemaphoreCreateInfo timelineInfo{};
        timelineInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        timelineInfo.pNext = &type;
        if (fns.createSemaphore(fns.device, &timelineInfo, nullptr,
                &hidden.timeline) != VK_SUCCESS) {
            destroyHiddenResources(hidden);
            return false;
        }

        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.queueFamilyIndex = queueFamily;
        if (fns.createCommandPool(fns.device, &poolInfo, nullptr,
                &hidden.pool) != VK_SUCCESS) {
            destroyHiddenResources(hidden);
            return false;
        }

        VkCommandBufferAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        alloc.commandPool = hidden.pool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = static_cast<uint32_t>(kHiddenProbeCount);
        std::vector<VkCommandBuffer> cmds(kHiddenProbeCount);
        if (fns.allocateCommandBuffers(fns.device, &alloc, cmds.data()) !=
            VK_SUCCESS) {
            destroyHiddenResources(hidden);
            return false;
        }
        // Allocated below the loader's trampoline, so stamp the dispatch
        // pointer before submitting or handing these command buffers to a
        // lower layer (validation needs it to find the device state).
        for (VkCommandBuffer cmd : cmds) {
            if (!cmd ||
                fns.setLoaderData(fns.device, cmd) != VK_SUCCESS) {
                destroyHiddenResources(hidden);
                return false;
            }
        }

        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        hidden.probes.resize(kHiddenProbeCount);
        for (size_t i = 0; i < kHiddenProbeCount; i++) {
            if (fns.beginCommandBuffer(cmds[i], &begin) != VK_SUCCESS ||
                fns.endCommandBuffer(cmds[i]) != VK_SUCCESS) {
                // Allocated command buffers belong to the pool.
                destroyHiddenResources(hidden);
                return false;
            }
            hidden.probes[i].cmd = cmds[i];
            VkSemaphoreCreateInfo probeInfo{};
            probeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            if (fns.createSemaphore(fns.device, &probeInfo, nullptr,
                    &hidden.probes[i].semaphore) != VK_SUCCESS) {
                destroyHiddenResources(hidden);
                return false;
            }
        }
        for (size_t i = 0; i < hiddenSemaphoreCount; i++) {
            VkSemaphoreCreateInfo acquireInfo{};
            acquireInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            VkSemaphore semaphore{};
            if (fns.createSemaphore(fns.device, &acquireInfo, nullptr,
                    &semaphore) != VK_SUCCESS) {
                destroyHiddenResources(hidden);
                return false;
            }
            hidden.hiddenAcquire.push_back(semaphore);
        }
        return true;
    }

    std::mutex g_mutex;
    std::unordered_map<VkInstance, InstanceData> g_instances;
    std::unordered_map<VkDevice, DeviceData> g_devices;
    std::unordered_map<VkQueue, VkDevice> g_queues;
    std::unordered_map<VkQueue, uint32_t> g_queueFamilies;
    VkInstance g_lastInstance{};

    template<typename T>
    T* findLayerStruct(void* next, VkStructureType type, VkLayerFunction function) {
        auto* current = static_cast<VkBaseOutStructure*>(next);
        while (current) {
            if (current->sType == type) {
                auto* info = reinterpret_cast<T*>(current);
                if (info->function == function)
                    return info;
            }
            current = current->pNext;
        }
        return nullptr;
    }

    InstanceData* getInstanceData(VkInstance instance) {
        std::lock_guard lock(g_mutex);
        auto it = g_instances.find(instance);
        return it == g_instances.end() ? nullptr : &it->second;
    }

    DeviceData* getDeviceData(VkDevice device) {
        std::lock_guard lock(g_mutex);
        auto it = g_devices.find(device);
        return it == g_devices.end() ? nullptr : &it->second;
    }

    std::unordered_set<std::string> deviceExtensions(
        PFN_vkGetInstanceProcAddr gipa,
        VkInstance instance,
        VkPhysicalDevice physdev
    ) {
        std::unordered_set<std::string> result;
        const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            gipa(instance, "vkEnumerateDeviceExtensionProperties"));
        if (!enumerate)
            return result;

        uint32_t count{0};
        if (enumerate(physdev, nullptr, &count, nullptr) != VK_SUCCESS)
            return result;
        std::vector<VkExtensionProperties> props(count);
        if (enumerate(physdev, nullptr, &count, props.data()) != VK_SUCCESS)
            return result;
        for (const auto& prop : props)
            result.emplace(prop.extensionName);
        return result;
    }

    /* Hooks */

    VKAPI_ATTR VkResult VKAPI_CALL hookCreateInstance(
        const VkInstanceCreateInfo* createInfo,
        const VkAllocationCallbacks* allocator,
        VkInstance* instance
    ) {
        auto* chain = findLayerStruct<VkLayerInstanceCreateInfo>(
            const_cast<void*>(createInfo->pNext),
            VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
            VK_LAYER_LINK_INFO
        );
        if (!chain || !chain->u.pLayerInfo)
            return VK_ERROR_INITIALIZATION_FAILED;

        auto* link = chain->u.pLayerInfo;
        const auto nextGipa = link->pfnNextGetInstanceProcAddr;
        chain->u.pLayerInfo = link->pNext;

        const auto create = reinterpret_cast<PFN_vkCreateInstance>(
            nextGipa(VK_NULL_HANDLE, "vkCreateInstance"));
        if (!create)
            return VK_ERROR_INITIALIZATION_FAILED;

        VkInstanceCreateInfo modified = *createInfo;
        std::vector<const char*> instanceExtensions;
        if (createInfo->ppEnabledExtensionNames) {
            for (uint32_t i = 0; i < createInfo->enabledExtensionCount; i++)
                instanceExtensions.push_back(createInfo->ppEnabledExtensionNames[i]);
        }
        bool surfaceCapabilities2 = false;
        bool addedSurfaceCapabilities2 = false;
        if (openfg_layer::presentTiming()) {
            bool hasSurface{false};
            for (const char* extension : instanceExtensions) {
                if (std::strcmp(extension,
                        VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) == 0) {
                    surfaceCapabilities2 = true;
                } else if (std::strcmp(extension,
                        VK_KHR_SURFACE_EXTENSION_NAME) == 0) {
                    hasSurface = true;
                }
            }
            if (hasSurface && !surfaceCapabilities2) {
                instanceExtensions.push_back(
                    VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
                surfaceCapabilities2 = true;
                addedSurfaceCapabilities2 = true;
                modified.enabledExtensionCount =
                    static_cast<uint32_t>(instanceExtensions.size());
                modified.ppEnabledExtensionNames = instanceExtensions.data();
            }
        }

        VkResult result = create(&modified, allocator, instance);
        if (result != VK_SUCCESS && addedSurfaceCapabilities2) {
            // The loader/driver may not expose VK_KHR_get_surface_capabilities2;
            // fall back to the application's original instance extensions.
            result = create(createInfo, allocator, instance);
            surfaceCapabilities2 = false;
        }
        if (result != VK_SUCCESS)
            return result;

        InstanceData data{};
        data.instance = *instance;
        data.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            nextGipa(*instance, "vkGetInstanceProcAddr"));
        data.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
            nextGipa(*instance, "vkGetDeviceProcAddr"));
        data.createDevice = reinterpret_cast<PFN_vkCreateDevice>(
            nextGipa(*instance, "vkCreateDevice"));
        data.destroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(
            nextGipa(*instance, "vkDestroyInstance"));
        data.surfaceCapabilities2 = surfaceCapabilities2;

        std::lock_guard lock(g_mutex);
        g_instances[*instance] = data;
        g_lastInstance = *instance;
        return VK_SUCCESS;
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookCreateDevice(
        VkPhysicalDevice physdev,
        const VkDeviceCreateInfo* createInfo,
        const VkAllocationCallbacks* allocator,
        VkDevice* device
    ) {
        auto* chain = findLayerStruct<VkLayerDeviceCreateInfo>(
            const_cast<void*>(createInfo->pNext),
            VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
            VK_LAYER_LINK_INFO
        );
        if (!chain || !chain->u.pLayerInfo)
            return VK_ERROR_INITIALIZATION_FAILED;

        auto* link = chain->u.pLayerInfo;
        const auto nextGipa = link->pfnNextGetInstanceProcAddr;
        const auto nextGdpa = link->pfnNextGetDeviceProcAddr;
        chain->u.pLayerInfo = link->pNext;

        auto* loaderData = findLayerStruct<VkLayerDeviceCreateInfo>(
            const_cast<void*>(createInfo->pNext),
            VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
            VK_LOADER_DATA_CALLBACK
        );
        const auto setLoaderData =
            loaderData ? loaderData->u.pfnSetDeviceLoaderData : nullptr;

        VkInstance instance{};
        bool instanceSurfaceCapabilities2{};
        {
            std::lock_guard lock(g_mutex);
            instance = g_lastInstance;
            const auto it = g_instances.find(instance);
            if (it != g_instances.end())
                instanceSurfaceCapabilities2 = it->second.surfaceCapabilities2;
        }

        // Add the external-memory, semaphore and timeline support the layer
        // needs. Anything already requested by the application is preserved.
        // These are enabled even when the process is not configured as active:
        // the layer is prepared in standby so a game can be attached live
        // from the window picker without restarting it.
        const auto supported = deviceExtensions(nextGipa, instance, physdev);
        bool timelineSupported{false};
        const auto queryFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
            nextGipa(instance, "vkGetPhysicalDeviceFeatures2"));
        if (queryFeatures2) {
            VkPhysicalDeviceVulkan12Features features12{};
            features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
            VkPhysicalDeviceFeatures2 features2{};
            features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            features2.pNext = &features12;
            queryFeatures2(physdev, &features2);
            timelineSupported = features12.timelineSemaphore == VK_TRUE;
        }

        std::vector<const char*> extensions;
        if (createInfo->ppEnabledExtensionNames) {
            for (uint32_t i = 0; i < createInfo->enabledExtensionCount; i++)
                extensions.push_back(createInfo->ppEnabledExtensionNames[i]);
        }
        auto addExtension = [&](const char* name) {
            if (supported.find(name) == supported.end())
                return;
            for (const char* existing : extensions) {
                if (std::strcmp(existing, name) == 0)
                    return;
            }
            extensions.push_back(name);
        };
        bool appUsesSwapchain{false};
        if (createInfo->ppEnabledExtensionNames) {
            for (uint32_t i = 0; i < createInfo->enabledExtensionCount; i++) {
                if (std::strcmp(createInfo->ppEnabledExtensionNames[i],
                        VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) {
                    appUsesSwapchain = true;
                    break;
                }
            }
        }
        addExtension(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
        addExtension(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
        addExtension(VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME);
        addExtension(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
        if (timelineSupported)
            addExtension(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
        addExtension(VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);

        bool presentId{false};
        bool presentTimingExt{false};
        bool presentWait2{false};
        VkPhysicalDevicePresentTimingFeaturesEXT timingFeatures{};
        timingFeatures.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT;
        if (openfg_layer::presentTiming() && appUsesSwapchain &&
            instanceSurfaceCapabilities2) {
            const auto features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                nextGipa(instance, "vkGetPhysicalDeviceFeatures2"));
            const bool hasPresentIdExt =
                supported.count(VK_KHR_PRESENT_ID_EXTENSION_NAME) != 0;
            const bool hasPresentWaitExt =
                supported.count(VK_KHR_PRESENT_WAIT_EXTENSION_NAME) != 0;
            const bool hasPresentId2Ext =
                supported.count(VK_KHR_PRESENT_ID_2_EXTENSION_NAME) != 0;
            const bool hasPresentWait2Ext =
                supported.count(VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME) != 0;
            const bool hasPresentTimingExt =
                supported.count(VK_EXT_PRESENT_TIMING_EXTENSION_NAME) != 0;
            const bool hasCalibratedKhr =
                supported.count(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) != 0;
            const bool hasCalibratedExt =
                supported.count(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) != 0;

            VkPhysicalDevicePresentWaitFeaturesKHR waitFeatures{};
            waitFeatures.sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
            VkPhysicalDevicePresentIdFeaturesKHR idFeatures{};
            idFeatures.sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
            VkPhysicalDevicePresentId2FeaturesKHR id2Features{};
            id2Features.sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR;
            VkPhysicalDevicePresentWait2FeaturesKHR wait2Features{};
            wait2Features.sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR;
            void* featureChain = nullptr;
            if (hasPresentWaitExt) {
                waitFeatures.pNext = featureChain;
                featureChain = &waitFeatures;
            }
            if (hasPresentIdExt) {
                idFeatures.pNext = featureChain;
                featureChain = &idFeatures;
            }
            if (hasPresentTimingExt) {
                timingFeatures.pNext = featureChain;
                featureChain = &timingFeatures;
            }
            if (hasPresentId2Ext) {
                id2Features.pNext = featureChain;
                featureChain = &id2Features;
            }
            if (hasPresentWait2Ext) {
                wait2Features.pNext = featureChain;
                featureChain = &wait2Features;
            }
            VkPhysicalDeviceFeatures2 features{};
            features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            features.pNext = featureChain;
            if (features2)
                features2(physdev, &features);
            presentId = hasPresentIdExt && hasPresentWaitExt &&
                idFeatures.presentId && waitFeatures.presentWait;
            const bool calibratedOk = hasCalibratedKhr || hasCalibratedExt;
            const bool timingReady = hasPresentTimingExt && hasPresentId2Ext &&
                id2Features.presentId2 && calibratedOk &&
                timingFeatures.presentTiming &&
                instanceSurfaceCapabilities2;
            presentTimingExt = timingReady;
            presentWait2 = timingReady && hasPresentWait2Ext &&
                wait2Features.presentWait2;
            if (openfg_layer::debug()) {
                VkPhysicalDeviceProperties props{};
                auto getProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
                    nextGipa(instance, "vkGetPhysicalDeviceProperties"));
                if (getProps)
                    getProps(physdev, &props);
                std::fprintf(stderr,
                    "[openfg] present timing probe: %s features2=%p id=%d wait=%d "
                    "ext=%d/%d timing=%d id2=%d wait2=%d ext_timing=%d caps2=%d\n",
                    props.deviceName, reinterpret_cast<void*>(features2),
                    idFeatures.presentId, waitFeatures.presentWait,
                    static_cast<int>(hasPresentIdExt),
                    static_cast<int>(hasPresentWaitExt),
                    timingFeatures.presentTiming, id2Features.presentId2,
                    wait2Features.presentWait2,
                    static_cast<int>(hasPresentTimingExt),
                    static_cast<int>(instanceSurfaceCapabilities2));
            }
            if (presentId) {
                addExtension(VK_KHR_PRESENT_ID_EXTENSION_NAME);
                addExtension(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
            }
            if (presentTimingExt) {
                addExtension(VK_EXT_PRESENT_TIMING_EXTENSION_NAME);
                addExtension(VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
                addExtension(hasCalibratedKhr
                    ? VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME
                    : VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
                if (presentWait2)
                    addExtension(VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME);
            }
        }

        VkDeviceCreateInfo modified = *createInfo;
        modified.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        modified.ppEnabledExtensionNames = extensions.data();

        VkPhysicalDeviceVulkan12Features features{};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        if (timelineSupported) {
            bool haveTimeline{false};
            auto* pnext = const_cast<VkBaseOutStructure*>(
                static_cast<const VkBaseOutStructure*>(modified.pNext));
            while (pnext) {
                if (pnext->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
                    reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(pnext)->timelineSemaphore = VK_TRUE;
                    haveTimeline = true;
                    break;
                }
                if (pnext->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES) {
                    reinterpret_cast<VkPhysicalDeviceTimelineSemaphoreFeatures*>(pnext)->timelineSemaphore = VK_TRUE;
                    haveTimeline = true;
                    break;
                }
                pnext = pnext->pNext;
            }
            if (!haveTimeline) {
                features.timelineSemaphore = VK_TRUE;
                features.pNext = const_cast<void*>(modified.pNext);
                modified.pNext = &features;
            }
        }

        VkPhysicalDevicePresentIdFeaturesKHR presentIdFeatures{};
        presentIdFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR;
        VkPhysicalDevicePresentWaitFeaturesKHR presentWaitFeatures{};
        presentWaitFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR;
        if (presentId || presentTimingExt) {
            bool haveId{false};
            bool haveWait{false};
            for (auto* pnext = const_cast<VkBaseOutStructure*>(
                     static_cast<const VkBaseOutStructure*>(modified.pNext));
                 pnext; pnext = pnext->pNext) {
                if (pnext->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR) {
                    reinterpret_cast<VkPhysicalDevicePresentIdFeaturesKHR*>(pnext)->presentId = VK_TRUE;
                    haveId = true;
                } else if (pnext->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR) {
                    reinterpret_cast<VkPhysicalDevicePresentWaitFeaturesKHR*>(pnext)->presentWait = VK_TRUE;
                    haveWait = true;
                }
            }
            if (presentId && (!haveId || !haveWait)) {
                presentIdFeatures.presentId = VK_TRUE;
                presentWaitFeatures.presentWait = VK_TRUE;
                presentIdFeatures.pNext = const_cast<void*>(modified.pNext);
                presentWaitFeatures.pNext = &presentIdFeatures;
                modified.pNext = &presentWaitFeatures;
            }
        }

        VkPhysicalDevicePresentTimingFeaturesEXT enableTiming{};
        enableTiming.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT;
        VkPhysicalDevicePresentId2FeaturesKHR enableId2{};
        enableId2.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR;
        VkPhysicalDevicePresentWait2FeaturesKHR enableWait2{};
        enableWait2.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR;
        if (presentTimingExt) {
            bool haveTiming{false};
            bool haveId2{false};
            bool haveWait2{false};
            for (auto* pnext = const_cast<VkBaseOutStructure*>(
                     static_cast<const VkBaseOutStructure*>(modified.pNext));
                 pnext; pnext = pnext->pNext) {
                if (pnext->sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT) {
                    reinterpret_cast<VkPhysicalDevicePresentTimingFeaturesEXT*>(pnext)
                        ->presentTiming = VK_TRUE;
                    haveTiming = true;
                } else if (pnext->sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR) {
                    reinterpret_cast<VkPhysicalDevicePresentId2FeaturesKHR*>(pnext)
                        ->presentId2 = VK_TRUE;
                    haveId2 = true;
                } else if (pnext->sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR) {
                    reinterpret_cast<VkPhysicalDevicePresentWait2FeaturesKHR*>(pnext)
                        ->presentWait2 = VK_TRUE;
                    haveWait2 = true;
                }
            }
            void* chain = const_cast<void*>(modified.pNext);
            if (!haveTiming) {
                enableTiming.presentTiming = VK_TRUE;
                enableTiming.pNext = chain;
                chain = &enableTiming;
            }
            if (!haveId2) {
                enableId2.presentId2 = VK_TRUE;
                enableId2.pNext = chain;
                chain = &enableId2;
            }
            if (presentWait2 && !haveWait2) {
                enableWait2.presentWait2 = VK_TRUE;
                enableWait2.pNext = chain;
                chain = &enableWait2;
            }
            modified.pNext = chain;
        }

        const auto create = reinterpret_cast<PFN_vkCreateDevice>(
            nextGipa(instance, "vkCreateDevice"));
        if (!create)
            return VK_ERROR_INITIALIZATION_FAILED;

        const VkResult result = create(physdev, &modified, allocator, device);
        if (result != VK_SUCCESS)
            return result;

        LayerDeviceFns fns{};
        fns.device = *device;
        fns.physdev = physdev;
        fns.instance = instance;
        fns.gdpa = nextGdpa;

        fns.getPhysDevProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            nextGipa(instance, "vkGetPhysicalDeviceProperties2"));
        if (!fns.getPhysDevProperties2) {
            fns.getPhysDevProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                nextGipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
        }
        fns.enumerateDeviceExtensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            nextGipa(instance, "vkEnumerateDeviceExtensionProperties"));
        fns.getPhysDevMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
            nextGipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
        fns.getQueueFamilyProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            nextGipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
        fns.getSurfaceSupport = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(
            nextGipa(instance, "vkGetPhysicalDeviceSurfaceSupportKHR"));
        fns.getSurfaceCapabilities = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
            nextGipa(instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
        fns.getSurfacePresentModes = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(
            nextGipa(instance, "vkGetPhysicalDeviceSurfacePresentModesKHR"));
        fns.getSurfaceCapabilities2 =
            reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
                nextGipa(instance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));

        const auto getDeviceProc = [&](const char* name) {
            return nextGdpa(*device, name);
        };
        fns.createSwapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(
            getDeviceProc("vkCreateSwapchainKHR"));
        fns.destroySwapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(
            getDeviceProc("vkDestroySwapchainKHR"));
        fns.setHdrMetadata = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(
            getDeviceProc("vkSetHdrMetadataEXT"));
        fns.queuePresent = reinterpret_cast<PFN_vkQueuePresentKHR>(
            getDeviceProc("vkQueuePresentKHR"));
        fns.waitForPresent = reinterpret_cast<PFN_vkWaitForPresentKHR>(
            getDeviceProc("vkWaitForPresentKHR"));
        fns.presentId = presentId && fns.waitForPresent;
        fns.waitForPresent2 = reinterpret_cast<PFN_vkWaitForPresent2KHR>(
            getDeviceProc("vkWaitForPresent2KHR"));
        fns.setSwapchainPresentTimingQueueSize =
            reinterpret_cast<PFN_vkSetSwapchainPresentTimingQueueSizeEXT>(
                getDeviceProc("vkSetSwapchainPresentTimingQueueSizeEXT"));
        fns.getSwapchainTimingProperties =
            reinterpret_cast<PFN_vkGetSwapchainTimingPropertiesEXT>(
                getDeviceProc("vkGetSwapchainTimingPropertiesEXT"));
        fns.getSwapchainTimeDomainProperties =
            reinterpret_cast<PFN_vkGetSwapchainTimeDomainPropertiesEXT>(
                getDeviceProc("vkGetSwapchainTimeDomainPropertiesEXT"));
        fns.getPastPresentationTiming =
            reinterpret_cast<PFN_vkGetPastPresentationTimingEXT>(
                getDeviceProc("vkGetPastPresentationTimingEXT"));
        fns.getCalibratedTimestamps =
            reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(
                getDeviceProc("vkGetCalibratedTimestampsKHR"));
        if (!fns.getCalibratedTimestamps) {
            fns.getCalibratedTimestamps =
                reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(
                    getDeviceProc("vkGetCalibratedTimestampsEXT"));
        }
        fns.presentTimingExt = presentTimingExt &&
            fns.setSwapchainPresentTimingQueueSize &&
            fns.getSwapchainTimingProperties &&
            fns.getSwapchainTimeDomainProperties &&
            fns.getPastPresentationTiming &&
            fns.getCalibratedTimestamps &&
            fns.getSurfaceCapabilities2;
        fns.presentWait2 = presentWait2 && fns.waitForPresent2;
        fns.getSwapchainImages = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(
            getDeviceProc("vkGetSwapchainImagesKHR"));
        fns.acquireNextImage = reinterpret_cast<PFN_vkAcquireNextImageKHR>(
            getDeviceProc("vkAcquireNextImageKHR"));
        fns.acquireNextImage2 = reinterpret_cast<PFN_vkAcquireNextImage2KHR>(
            getDeviceProc("vkAcquireNextImage2KHR"));
        fns.getSemaphoreCounterValue = reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(
            getDeviceProc("vkGetSemaphoreCounterValue"));
        if (!fns.getSemaphoreCounterValue) {
            fns.getSemaphoreCounterValue =
                reinterpret_cast<PFN_vkGetSemaphoreCounterValue>(
                    getDeviceProc("vkGetSemaphoreCounterValueKHR"));
        }
        fns.waitSemaphores = reinterpret_cast<PFN_vkWaitSemaphores>(
            getDeviceProc("vkWaitSemaphores"));
        if (!fns.waitSemaphores) {
            fns.waitSemaphores = reinterpret_cast<PFN_vkWaitSemaphores>(
                getDeviceProc("vkWaitSemaphoresKHR"));
        }
        fns.timelineSemaphore = timelineSupported &&
            fns.getSemaphoreCounterValue && fns.waitSemaphores;
        fns.getDeviceQueue = reinterpret_cast<PFN_vkGetDeviceQueue>(
            getDeviceProc("vkGetDeviceQueue"));
        fns.getDeviceQueue2 = reinterpret_cast<PFN_vkGetDeviceQueue2>(
            getDeviceProc("vkGetDeviceQueue2"));
        fns.setLoaderData = setLoaderData;
        fns.queueSubmit = reinterpret_cast<PFN_vkQueueSubmit>(
            getDeviceProc("vkQueueSubmit"));
        fns.queueSubmit2 = reinterpret_cast<PFN_vkQueueSubmit2>(
            getDeviceProc("vkQueueSubmit2"));
        fns.queueSubmit2KHR = reinterpret_cast<PFN_vkQueueSubmit2KHR>(
            getDeviceProc("vkQueueSubmit2KHR"));
        if (!fns.queueSubmit2KHR)
            fns.queueSubmit2KHR = fns.queueSubmit2;
        fns.queueWaitIdle = reinterpret_cast<PFN_vkQueueWaitIdle>(
            getDeviceProc("vkQueueWaitIdle"));
        fns.createCommandPool = reinterpret_cast<PFN_vkCreateCommandPool>(
            getDeviceProc("vkCreateCommandPool"));
        fns.destroyCommandPool = reinterpret_cast<PFN_vkDestroyCommandPool>(
            getDeviceProc("vkDestroyCommandPool"));
        fns.allocateCommandBuffers = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
            getDeviceProc("vkAllocateCommandBuffers"));
        fns.resetCommandBuffer = reinterpret_cast<PFN_vkResetCommandBuffer>(
            getDeviceProc("vkResetCommandBuffer"));
        fns.beginCommandBuffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(
            getDeviceProc("vkBeginCommandBuffer"));
        fns.endCommandBuffer = reinterpret_cast<PFN_vkEndCommandBuffer>(
            getDeviceProc("vkEndCommandBuffer"));
        fns.cmdPipelineBarrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(
            getDeviceProc("vkCmdPipelineBarrier"));
        fns.cmdBlitImage = reinterpret_cast<PFN_vkCmdBlitImage>(
            getDeviceProc("vkCmdBlitImage"));
        fns.createSemaphore = reinterpret_cast<PFN_vkCreateSemaphore>(
            getDeviceProc("vkCreateSemaphore"));
        fns.destroySemaphore = reinterpret_cast<PFN_vkDestroySemaphore>(
            getDeviceProc("vkDestroySemaphore"));
        fns.importSemaphoreFd = reinterpret_cast<PFN_vkImportSemaphoreFdKHR>(
            getDeviceProc("vkImportSemaphoreFdKHR"));
        fns.createFence = reinterpret_cast<PFN_vkCreateFence>(
            getDeviceProc("vkCreateFence"));
        fns.destroyFence = reinterpret_cast<PFN_vkDestroyFence>(
            getDeviceProc("vkDestroyFence"));
        fns.waitForFences = reinterpret_cast<PFN_vkWaitForFences>(
            getDeviceProc("vkWaitForFences"));
        fns.getFenceStatus = reinterpret_cast<PFN_vkGetFenceStatus>(
            getDeviceProc("vkGetFenceStatus"));
        fns.resetFences = reinterpret_cast<PFN_vkResetFences>(
            getDeviceProc("vkResetFences"));
        fns.deviceWaitIdle = reinterpret_cast<PFN_vkDeviceWaitIdle>(
            getDeviceProc("vkDeviceWaitIdle"));
        fns.createImage = reinterpret_cast<PFN_vkCreateImage>(
            getDeviceProc("vkCreateImage"));
        fns.destroyImage = reinterpret_cast<PFN_vkDestroyImage>(
            getDeviceProc("vkDestroyImage"));
        fns.getImageMemoryRequirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
            getDeviceProc("vkGetImageMemoryRequirements"));
        fns.getMemoryFd = reinterpret_cast<PFN_vkGetMemoryFdKHR>(
            getDeviceProc("vkGetMemoryFdKHR"));
        fns.getMemoryFdProperties = reinterpret_cast<PFN_vkGetMemoryFdPropertiesKHR>(
            getDeviceProc("vkGetMemoryFdPropertiesKHR"));
        fns.allocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(
            getDeviceProc("vkAllocateMemory"));
        fns.freeMemory = reinterpret_cast<PFN_vkFreeMemory>(
            getDeviceProc("vkFreeMemory"));
        fns.bindImageMemory = reinterpret_cast<PFN_vkBindImageMemory>(
            getDeviceProc("vkBindImageMemory"));
        fns.externalMemoryFd = supported.count(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) != 0;
        fns.externalSemaphoreFd = supported.count(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME) != 0;
        fns.externalDmaBuf = supported.count(VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME) != 0;

        // Preferred family for the layer's command buffers. The swapchain
        // hook refines this to the family that actually supports present.
        if (fns.getQueueFamilyProperties) {
            uint32_t count{0};
            fns.getQueueFamilyProperties(physdev, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            fns.getQueueFamilyProperties(physdev, &count, families.data());
            for (uint32_t i = 0; i < count; i++) {
                if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                    fns.queueFamily = i;
                    break;
                }
            }
        }

        std::lock_guard lock(g_mutex);
        g_devices[*device] = DeviceData{ .fns = fns };
        return VK_SUCCESS;
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookCreateSwapchain(
        VkDevice device,
        const VkSwapchainCreateInfoKHR* createInfo,
        const VkAllocationCallbacks* allocator,
        VkSwapchainKHR* swapchain
    ) {
        auto* data = getDeviceData(device);
        if (!data || !data->fns.createSwapchain)
            return VK_ERROR_INITIALIZATION_FAILED;

        const uint32_t multiplier = openfg_layer::multiplier();

        VkSwapchainCreateInfoKHR modified = *createInfo;
        modified.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT;

        bool requestPresentTiming{false};
        bool requestPresentWait2{false};
        VkPresentStageFlagsEXT presentTimingStages{};
        const char* presentApiEnv = std::getenv("OPENFG_PRESENT_API");
        const bool wantTimingExtension = !presentApiEnv || !*presentApiEnv ||
            std::strcmp(presentApiEnv, "timing") == 0;
        const bool wantWait2 = wantTimingExtension ||
            std::strcmp(presentApiEnv, "wait2") == 0;
        if (openfg_layer::presentTiming() &&
            (data->fns.presentTimingExt || data->fns.presentWait2) &&
            data->fns.getSurfaceCapabilities2) {
            VkSurfaceCapabilitiesPresentId2KHR id2Caps{};
            id2Caps.sType =
                VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR;
            VkSurfaceCapabilitiesPresentWait2KHR wait2Caps{};
            wait2Caps.sType =
                VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR;
            wait2Caps.pNext = &id2Caps;
            VkPresentTimingSurfaceCapabilitiesEXT timingCaps{};
            timingCaps.sType =
                VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT;
            timingCaps.pNext = &wait2Caps;
            VkPhysicalDeviceSurfaceInfo2KHR surfaceInfo{};
            surfaceInfo.sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR;
            surfaceInfo.surface = modified.surface;
            VkSurfaceCapabilities2KHR caps2{};
            caps2.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR;
            caps2.pNext = &timingCaps;
            if (data->fns.getSurfaceCapabilities2(data->fns.physdev,
                    &surfaceInfo, &caps2) == VK_SUCCESS) {
                const bool timingSurface = wantTimingExtension &&
                    data->fns.presentTimingExt &&
                    timingCaps.presentTimingSupported &&
                    id2Caps.presentId2Supported;
                if (timingSurface) {
                    requestPresentTiming = true;
                    modified.flags |= VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT |
                        VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR;
                    constexpr VkPresentStageFlagsEXT allStages =
                        VK_PRESENT_STAGE_QUEUE_OPERATIONS_END_BIT_EXT |
                        VK_PRESENT_STAGE_REQUEST_DEQUEUED_BIT_EXT |
                        VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT |
                        VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT;
                    presentTimingStages =
                        timingCaps.presentStageQueries & allStages;
                    if (!presentTimingStages) {
                        presentTimingStages =
                            VK_PRESENT_STAGE_QUEUE_OPERATIONS_END_BIT_EXT;
                    }
                }
                if (wantWait2 && data->fns.presentWait2 &&
                    id2Caps.presentId2Supported &&
                    wait2Caps.presentWait2Supported) {
                    requestPresentWait2 = true;
                    modified.flags |=
                        VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR |
                        VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR;
                }
                if (openfg_layer::debug()) {
                    std::fprintf(stderr,
                        "[openfg] swapchain present timing surface: "
                        "timing=%d id2=%d wait2=%d absolute=%d relative=%d "
                        "stages=0x%x\n",
                        timingCaps.presentTimingSupported,
                        id2Caps.presentId2Supported,
                        wait2Caps.presentWait2Supported,
                        timingCaps.presentAtAbsoluteTimeSupported,
                        timingCaps.presentAtRelativeTimeSupported,
                        static_cast<unsigned>(presentTimingStages));
                }
            }
        }

        // Pick the present family that can also run the layer's blits. If the
        // application presents from another family, the layer falls back.
        uint32_t presentFamily{UINT32_MAX};
        if (data->fns.getSurfaceSupport &&
            data->fns.getQueueFamilyProperties) {
            uint32_t count{0};
            data->fns.getQueueFamilyProperties(data->fns.physdev, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            data->fns.getQueueFamilyProperties(data->fns.physdev, &count, families.data());

            auto supports = [&](uint32_t family) {
                if ((families[family].queueFlags & VK_QUEUE_TRANSFER_BIT) == 0)
                    return false;
                VkBool32 supported{VK_FALSE};
                data->fns.getSurfaceSupport(
                    data->fns.physdev, family, modified.surface, &supported);
                return supported == VK_TRUE;
            };
            if (data->fns.queueFamily < count && supports(data->fns.queueFamily)) {
                presentFamily = data->fns.queueFamily;
            } else {
                for (uint32_t i = 0; i < count; i++) {
                    if (supports(i)) {
                        presentFamily = i;
                        break;
                    }
                }
            }
        }

        const bool srgb =
            modified.imageFormat == VK_FORMAT_B8G8R8A8_SRGB ||
            modified.imageFormat == VK_FORMAT_R8G8B8A8_SRGB;
        const std::string imageMode = openfg_layer::extraSwapchainImages();
        const bool addImages = imageMode == "always" ||
            (imageMode == "auto" && !srgb);

        VkSurfaceCapabilitiesKHR caps{};
        bool haveCaps{false};
        if (data->fns.getSurfaceCapabilities) {
            if (data->fns.getSurfaceCapabilities(
                    data->fns.physdev, modified.surface, &caps) == VK_SUCCESS)
                haveCaps = true;
        }

        // Opt-in experiment: FIFO throttles inserted presents to one per
        // refresh interval, so a doubled present stream loses source frames.
        // MAILBOX keeps the latest image and avoids that throttle when the
        // surface supports it. For explicit experiments also replace
        // FIFO_RELAXED and IMMEDIATE; leave the application's mode untouched
        // unless requested.
        if (openfg_layer::presentMode() == "mailbox" &&
            data->fns.getSurfacePresentModes) {
            uint32_t modeCount{0};
            if (data->fns.getSurfacePresentModes(data->fns.physdev,
                    modified.surface, &modeCount, nullptr) == VK_SUCCESS &&
                modeCount > 0) {
                std::vector<VkPresentModeKHR> modes(modeCount);
                if (data->fns.getSurfacePresentModes(data->fns.physdev,
                        modified.surface, &modeCount, modes.data()) == VK_SUCCESS) {
                    const bool mailboxSupported =
                        std::find(modes.begin(), modes.end(),
                            VK_PRESENT_MODE_MAILBOX_KHR) != modes.end();
                    modified.presentMode = openfg_layer::resolvePresentMode(
                        modified.presentMode, "mailbox", mailboxSupported);
                }
            }
        }

        if (addImages) {
            uint32_t images = modified.minImageCount + multiplier;
            if (haveCaps && caps.maxImageCount > 0)
                images = std::min(images, caps.maxImageCount);
            if (!haveCaps)
                images = std::min(images, 8u);
            modified.minImageCount = std::max(modified.minImageCount, images);
        }

        // "auto" on sRGB swapchains: keep the application-visible image count
        // unchanged (Path of Exile 2 crashes if its count changes), but add
        // extra images and hide them from the application. The application's
        // vkGetSwapchainImagesKHR and vkAcquireNextImageKHR hooks expose only
        // the original count while the layer uses the hidden images for
        // generated frames.
        HiddenSwapchain hidden;
        bool hiddenReady{false};
        uint32_t hiddenVisibleCount{};
        if (imageMode == "auto" && srgb && openfg_layer::enabled()) {
            const uint32_t driverMin = haveCaps ? caps.minImageCount : 0;
            hiddenVisibleCount = std::max(createInfo->minImageCount, driverMin);
            uint32_t target = hiddenVisibleCount + multiplier;
            if (haveCaps && caps.maxImageCount > 0)
                target = std::min(target, caps.maxImageCount);
            if (target > hiddenVisibleCount) {
                VkQueue hiddenQueue{VK_NULL_HANDLE};
                if (presentFamily != UINT32_MAX && data->fns.getDeviceQueue) {
                    data->fns.getDeviceQueue(device, presentFamily, 0,
                        &hiddenQueue);
                    // Queue obtained below the loader's trampoline.
                    if (hiddenQueue && data->fns.setLoaderData &&
                        data->fns.setLoaderData(device, hiddenQueue) != VK_SUCCESS)
                        hiddenQueue = VK_NULL_HANDLE;
                }
                size_t hiddenSems = 8;
                if (haveCaps && caps.maxImageCount > hiddenVisibleCount) {
                    hiddenSems = std::max<size_t>(hiddenSems,
                        caps.maxImageCount - hiddenVisibleCount);
                }
                if (prepareHiddenSwapchain(hidden, data->fns, hiddenQueue,
                        presentFamily, hiddenSems)) {
                    hiddenReady = true;
                    modified.minImageCount = std::max(modified.minImageCount,
                        target);
                } else if (openfg_layer::debug()) {
                    std::fprintf(stderr,
                        "[openfg] swapchain: hidden extra images unavailable; "
                        "keeping sRGB image count\n");
                }
            }
        }

        const VkSwapchainCreateFlagsKHR addedPresentFlags =
            modified.flags & (VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT |
                VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR |
                VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR);
        VkResult result = data->fns.createSwapchain(device, &modified, allocator, swapchain);
        if (result != VK_SUCCESS && addedPresentFlags) {
            if (openfg_layer::debug()) {
                std::fprintf(stderr,
                    "[openfg] swapchain present timing flags failed (%d); "
                    "retrying without\n", static_cast<int>(result));
            }
            requestPresentTiming = false;
            requestPresentWait2 = false;
            modified.flags &= ~addedPresentFlags;
            result = data->fns.createSwapchain(device, &modified, allocator, swapchain);
        }
        if (result != VK_SUCCESS) {
            if (hiddenReady) {
                if (hidden.fns.deviceWaitIdle)
                    hidden.fns.deviceWaitIdle(hidden.fns.device);
                destroyHiddenResources(hidden);
            }
            return result;
        }

        bool presentTimingEnabled{false};
        const bool presentWait2Enabled = requestPresentWait2 && data->fns.presentWait2;
        VkTimeDomainKHR timingDomain{VK_TIME_DOMAIN_MAX_ENUM_KHR};
        uint64_t timingDomainId{};
        if (requestPresentTiming && data->fns.presentTimingExt) {
            bool ready = true;
            if (data->fns.setSwapchainPresentTimingQueueSize &&
                data->fns.getSwapchainTimingProperties &&
                data->fns.getSwapchainTimeDomainProperties) {
                const VkResult queueResult =
                    data->fns.setSwapchainPresentTimingQueueSize(
                        device, *swapchain, 128);
                if (queueResult != VK_SUCCESS) {
                    ready = false;
                    if (openfg_layer::debug()) {
                        std::fprintf(stderr,
                            "[openfg] present timing queue size failed (%d)\n",
                            static_cast<int>(queueResult));
                    }
                }
            } else {
                ready = false;
            }
            if (ready) {
                VkSwapchainTimeDomainPropertiesEXT query{};
                query.sType =
                    VK_STRUCTURE_TYPE_SWAPCHAIN_TIME_DOMAIN_PROPERTIES_EXT;
                uint64_t domainsCounter{0};
                if (data->fns.getSwapchainTimeDomainProperties(device,
                        *swapchain, &query, &domainsCounter) == VK_SUCCESS &&
                    query.timeDomainCount > 0) {
                    std::vector<VkTimeDomainKHR> domains(query.timeDomainCount);
                    std::vector<uint64_t> ids(query.timeDomainCount);
                    VkSwapchainTimeDomainPropertiesEXT properties{};
                    properties.sType =
                        VK_STRUCTURE_TYPE_SWAPCHAIN_TIME_DOMAIN_PROPERTIES_EXT;
                    properties.timeDomainCount = query.timeDomainCount;
                    properties.pTimeDomains = domains.data();
                    properties.pTimeDomainIds = ids.data();
                    if (data->fns.getSwapchainTimeDomainProperties(device,
                            *swapchain, &properties, &domainsCounter) ==
                        VK_SUCCESS) {
                        auto choose = [&](VkTimeDomainKHR wanted) -> bool {
                            for (uint32_t i = 0; i < properties.timeDomainCount;
                                 i++) {
                                if (domains[i] == wanted) {
                                    timingDomain = domains[i];
                                    timingDomainId = ids[i];
                                    return true;
                                }
                            }
                            return false;
                        };
                        const bool chosen =
                            choose(VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR) ||
                            choose(VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_KHR) ||
                            choose(VK_TIME_DOMAIN_SWAPCHAIN_LOCAL_EXT) ||
                            choose(VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT) ||
                            (properties.timeDomainCount > 0 &&
                                (timingDomain = domains[0],
                                    timingDomainId = ids[0], true));
                        if (chosen) {
                            presentTimingEnabled = true;
                        }
                        if (openfg_layer::debug()) {
                            std::fprintf(stderr,
                                "[openfg] present timing domains=%u chosen=%d id=%llu:",
                                properties.timeDomainCount,
                                static_cast<int>(timingDomain),
                                static_cast<unsigned long long>(timingDomainId));
                            for (uint32_t i = 0; i < properties.timeDomainCount;
                                 i++) {
                                std::fprintf(stderr, " %d#%llu",
                                    static_cast<int>(domains[i]),
                                    static_cast<unsigned long long>(ids[i]));
                            }
                            std::fprintf(stderr, "\n");
                        }
                    }
                }
            }
            if (!presentTimingEnabled && openfg_layer::debug()) {
                std::fprintf(stderr,
                    "[openfg] present timing unavailable on swapchain; "
                    "using legacy present wait\n");
            }
        }

        uint32_t count{0};
        if (data->fns.getSwapchainImages(device, *swapchain, &count, nullptr) != VK_SUCCESS) {
            if (hiddenReady) {
                if (hidden.fns.deviceWaitIdle)
                    hidden.fns.deviceWaitIdle(hidden.fns.device);
                destroyHiddenResources(hidden);
            }
            return VK_SUCCESS;
        }
        std::vector<VkImage> images(count);
        if (data->fns.getSwapchainImages(device, *swapchain, &count, images.data()) != VK_SUCCESS) {
            if (hiddenReady) {
                if (hidden.fns.deviceWaitIdle)
                    hidden.fns.deviceWaitIdle(hidden.fns.device);
                destroyHiddenResources(hidden);
            }
            return VK_SUCCESS;
        }

        if (hiddenReady) {
            const size_t hiddenCount = count > hiddenVisibleCount
                ? count - hiddenVisibleCount : 0;
            if (hiddenCount > 0 &&
                hidden.hiddenAcquire.size() >= hiddenCount) {
                hidden.swapchain = *swapchain;
                hidden.visibleCount = hiddenVisibleCount;
                hidden.images = images;
                hidden.hiddenHeld.assign(count, false);
                {
                    std::lock_guard lock(g_mutex);
                    g_hidden[*swapchain] = std::make_shared<HiddenSwapchain>(
                        std::move(hidden));
                }
            } else {
                if (openfg_layer::debug())
                    std::fprintf(stderr,
                        "[openfg] swapchain: hidden image pool too small "
                        "(%zu images, %zu slots); exposing all\n",
                        static_cast<size_t>(count), hidden.hiddenAcquire.size());
                destroyHiddenResources(hidden);
                hiddenReady = false;
            }
        }

        if (openfg_layer::debug()) {
            if (hiddenReady) {
                std::fprintf(stderr,
                    "[openfg] swapchain: %ux%u, minImageCount=%u, family=%u, "
                    "images=%u visible=%u\n",
                    modified.imageExtent.width, modified.imageExtent.height,
                    modified.minImageCount, presentFamily, count,
                    hiddenVisibleCount);
            } else {
                std::fprintf(stderr,
                    "[openfg] swapchain: %ux%u, minImageCount=%u, family=%u\n",
                    modified.imageExtent.width, modified.imageExtent.height,
                    modified.minImageCount, presentFamily);
            }
        }

        openfg_layer::SwapchainInfo info{};
        info.device = device;
        info.swapchain = *swapchain;
        info.format = modified.imageFormat;
        info.colorSpace = modified.imageColorSpace;
        info.presentMode = modified.presentMode;
        info.extent = modified.imageExtent;
        info.queueFamily = presentFamily;
        info.images = std::move(images);
        info.presentTiming = presentTimingEnabled;
        info.presentWait2 = presentWait2Enabled;
        info.timingDomain = timingDomain;
        info.timingDomainId = timingDomainId;
        info.timingStages = presentTimingStages;
        openfg_layer::addSwapchain(data->fns, info);
        return VK_SUCCESS;
    }

    void destroyHiddenSwapchain(VkDevice device, VkSwapchainKHR swapchain) {
        std::shared_ptr<HiddenSwapchain> hidden;
        {
            std::lock_guard lock(g_mutex);
            auto it = g_hidden.find(swapchain);
            if (it == g_hidden.end())
                return;
            hidden = std::move(it->second);
            g_hidden.erase(it);
        }
        if (!hidden)
            return;
        if (hidden->fns.deviceWaitIdle)
            hidden->fns.deviceWaitIdle(device);
        destroyHiddenResources(*hidden);
    }

    VkResult proxyAcquire(
        HiddenSwapchain& hidden,
        uint64_t timeout,
        VkSemaphore semaphore,
        VkFence fence,
        uint32_t* pImageIndex,
        bool useAcquire2,
        uint32_t deviceMask
    ) {
        using namespace std::chrono;
        const auto started = steady_clock::now();
        const auto& fns = hidden.fns;
        bool suboptimal{false};
        for (;;) {
            uint64_t remaining = timeout;
            if (timeout != UINT64_MAX) {
                const auto elapsed = static_cast<uint64_t>(
                    duration_cast<nanoseconds>(steady_clock::now() - started)
                        .count());
                remaining = elapsed >= timeout ? 0 : timeout - elapsed;
            }

            size_t probeIndex = kHiddenProbeCount;
            {
                std::lock_guard lock(g_mutex);
                uint64_t completed{};
                if (fns.getSemaphoreCounterValue(fns.device, hidden.timeline,
                        &completed) != VK_SUCCESS)
                    return VK_ERROR_DEVICE_LOST;
                for (size_t i = 0; i < hidden.probes.size(); i++) {
                    if (!hidden.probes[i].busy &&
                        hidden.probes[i].timelineValue <= completed) {
                        probeIndex = i;
                        break;
                    }
                }
                if (probeIndex == kHiddenProbeCount) {
                    size_t oldest = 0;
                    for (size_t i = 1; i < hidden.probes.size(); i++) {
                        if (!hidden.probes[i].busy &&
                            hidden.probes[i].timelineValue <
                                hidden.probes[oldest].timelineValue)
                            oldest = i;
                    }
                    if (hidden.probes[oldest].busy)
                        return VK_TIMEOUT;
                    VkSemaphoreWaitInfo wait{};
                    wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
                    wait.semaphoreCount = 1;
                    wait.pSemaphores = &hidden.timeline;
                    wait.pValues = &hidden.probes[oldest].timelineValue;
                    if (fns.waitSemaphores(fns.device, &wait, UINT64_MAX) !=
                        VK_SUCCESS)
                        return VK_ERROR_DEVICE_LOST;
                    probeIndex = oldest;
                }
                hidden.probes[probeIndex].busy = true;
            }

            uint32_t index{};
            VkResult result{};
            {
                openfg_layer::OptionalQueueLock queueLock;
                if (useAcquire2 && fns.acquireNextImage2) {
                    VkAcquireNextImageInfoKHR info{};
                    info.sType = VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR;
                    info.swapchain = hidden.swapchain;
                    info.timeout = remaining;
                    info.semaphore = hidden.probes[probeIndex].semaphore;
                    info.fence = VK_NULL_HANDLE;
                    info.deviceMask = deviceMask;
                    result = fns.acquireNextImage2(fns.device, &info, &index);
                } else {
                    result = fns.acquireNextImage(fns.device, hidden.swapchain,
                        remaining, hidden.probes[probeIndex].semaphore,
                        VK_NULL_HANDLE, &index);
                }
            }
            if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
                std::lock_guard lock(g_mutex);
                hidden.probes[probeIndex].busy = false;
                return result;
            }
            if (result == VK_SUBOPTIMAL_KHR)
                suboptimal = true;

            std::lock_guard lock(g_mutex);
            auto& probe = hidden.probes[probeIndex];
            const uint64_t timelineValue = ++hidden.timelineValue;
            probe.timelineValue = timelineValue;

            const bool hiddenImage = index >= hidden.visibleCount;
            VkSemaphore signalSemaphore = VK_NULL_HANDLE;
            if (hiddenImage) {
                if (index >= hidden.images.size() ||
                    index - hidden.visibleCount >=
                        hidden.hiddenAcquire.size()) {
                    probe.busy = false;
                    return VK_ERROR_INITIALIZATION_FAILED;
                }
                signalSemaphore =
                    hidden.hiddenAcquire[index - hidden.visibleCount];
                hidden.hiddenHeld[index] = true;
            } else {
                signalSemaphore = semaphore;
            }

            VkSemaphore signalSemaphores[3]{};
            uint64_t signalValues[3]{0, 0, 0};
            uint32_t signalCount{0};
            if (signalSemaphore)
                signalSemaphores[signalCount++] = signalSemaphore;
            signalSemaphores[signalCount] = hidden.timeline;
            signalValues[signalCount] = timelineValue;
            signalCount++;

            uint64_t waitValue{0};
            VkTimelineSemaphoreSubmitInfo timeline{};
            timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            timeline.waitSemaphoreValueCount = 1;
            timeline.pWaitSemaphoreValues = &waitValue;
            timeline.signalSemaphoreValueCount = signalCount;
            timeline.pSignalSemaphoreValues = signalValues;

            VkPipelineStageFlags waitStage =
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.pNext = &timeline;
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &probe.semaphore;
            submit.pWaitDstStageMask = &waitStage;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &probe.cmd;
            submit.signalSemaphoreCount = signalCount;
            submit.pSignalSemaphores = signalSemaphores;

            const VkFence submitFence =
                hiddenImage ? VK_NULL_HANDLE : fence;
            VkResult submitResult{};
            {
                openfg_layer::OptionalQueueLock queueLock;
                submitResult = fns.queueSubmit(hidden.queue, 1, &submit,
                    submitFence);
            }
            if (submitResult != VK_SUCCESS) {
                probe.busy = false;
                return VK_ERROR_DEVICE_LOST;
            }
            probe.busy = false;
            if (hiddenImage)
                continue;

            *pImageIndex = index;
            return suboptimal ? VK_SUBOPTIMAL_KHR : VK_SUCCESS;
        }
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookGetSwapchainImagesKHR(
        VkDevice device,
        VkSwapchainKHR swapchain,
        uint32_t* pSwapchainImageCount,
        VkImage* pSwapchainImages
    ) {
        auto* data = getDeviceData(device);
        if (!data || !data->fns.getSwapchainImages)
            return VK_ERROR_INITIALIZATION_FAILED;

        std::shared_ptr<HiddenSwapchain> hidden;
        {
            std::lock_guard lock(g_mutex);
            auto it = g_hidden.find(swapchain);
            if (it != g_hidden.end())
                hidden = it->second;
        }
        if (!hidden) {
            openfg_layer::OptionalQueueLock queueLock;
            return data->fns.getSwapchainImages(device, swapchain,
                pSwapchainImageCount, pSwapchainImages);
        }
        if (!pSwapchainImageCount)
            return VK_ERROR_INITIALIZATION_FAILED;
        if (!pSwapchainImages) {
            *pSwapchainImageCount = hidden->visibleCount;
            return VK_SUCCESS;
        }
        const uint32_t write = std::min(*pSwapchainImageCount,
            hidden->visibleCount);
        for (uint32_t i = 0; i < write; i++)
            pSwapchainImages[i] = hidden->images[i];
        *pSwapchainImageCount = write;
        return write < hidden->visibleCount ? VK_INCOMPLETE : VK_SUCCESS;
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookAcquireNextImageKHR(
        VkDevice device,
        VkSwapchainKHR swapchain,
        uint64_t timeout,
        VkSemaphore semaphore,
        VkFence fence,
        uint32_t* pImageIndex
    ) {
        if (openfg_layer::pacedPresentRequested())
            openfg_layer::drainDevicePacing(device);
        std::shared_ptr<HiddenSwapchain> hidden;
        {
            std::lock_guard lock(g_mutex);
            auto it = g_hidden.find(swapchain);
            if (it != g_hidden.end())
                hidden = it->second;
        }
        if (!hidden) {
            auto* data = getDeviceData(device);
            if (!data || !data->fns.acquireNextImage)
                return VK_ERROR_INITIALIZATION_FAILED;
            openfg_layer::OptionalQueueLock queueLock;
            return data->fns.acquireNextImage(device, swapchain, timeout,
                semaphore, fence, pImageIndex);
        }
        return proxyAcquire(*hidden, timeout, semaphore, fence, pImageIndex,
            false, 0);
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookAcquireNextImage2KHR(
        VkDevice device,
        const VkAcquireNextImageInfoKHR* info,
        uint32_t* pImageIndex
    ) {
        if (!info || !pImageIndex)
            return VK_ERROR_INITIALIZATION_FAILED;
        if (openfg_layer::pacedPresentRequested())
            openfg_layer::drainDevicePacing(device);
        std::shared_ptr<HiddenSwapchain> hidden;
        {
            std::lock_guard lock(g_mutex);
            auto it = g_hidden.find(info->swapchain);
            if (it != g_hidden.end())
                hidden = it->second;
        }
        if (!hidden) {
            auto* data = getDeviceData(device);
            if (!data || !data->fns.acquireNextImage2)
                return VK_ERROR_INITIALIZATION_FAILED;
            openfg_layer::OptionalQueueLock queueLock;
            return data->fns.acquireNextImage2(device, info, pImageIndex);
        }
        return proxyAcquire(*hidden, info->timeout, info->semaphore,
            info->fence, pImageIndex, true, info->deviceMask);
    }

    VKAPI_ATTR void VKAPI_CALL hookDestroySwapchain(
        VkDevice device,
        VkSwapchainKHR swapchain,
        const VkAllocationCallbacks* allocator
    ) {
        openfg_layer::removeSwapchain(device, swapchain);
        destroyHiddenSwapchain(device, swapchain);
        auto* data = getDeviceData(device);
        if (data && data->fns.destroySwapchain)
            data->fns.destroySwapchain(device, swapchain, allocator);
    }

    VKAPI_ATTR void VKAPI_CALL hookSetHdrMetadata(
        VkDevice device,
        uint32_t swapchainCount,
        const VkSwapchainKHR* swapchains,
        const VkHdrMetadataEXT* metadata
    ) {
        auto* data = getDeviceData(device);
        if (!data)
            return;
        if (swapchains && metadata) {
            for (uint32_t i = 0; i < swapchainCount; i++)
                openfg_layer::setSwapchainHdrMetadata(
                    swapchains[i], metadata[i]);
        }
        if (data->fns.setHdrMetadata)
            data->fns.setHdrMetadata(
                device, swapchainCount, swapchains, metadata);
    }

    VKAPI_ATTR void VKAPI_CALL hookGetDeviceQueue(
        VkDevice device,
        uint32_t queueFamilyIndex,
        uint32_t queueIndex,
        VkQueue* queue
    ) {
        auto* data = getDeviceData(device);
        if (!data || !data->fns.getDeviceQueue)
            return;
        data->fns.getDeviceQueue(device, queueFamilyIndex, queueIndex, queue);
        if (*queue) {
            std::lock_guard lock(g_mutex);
            g_queues[*queue] = device;
            g_queueFamilies[*queue] = queueFamilyIndex;
        }
    }

    VKAPI_ATTR void VKAPI_CALL hookGetDeviceQueue2(
        VkDevice device,
        const VkDeviceQueueInfo2* info,
        VkQueue* queue
    ) {
        auto* data = getDeviceData(device);
        if (!data || !data->fns.getDeviceQueue2)
            return;
        data->fns.getDeviceQueue2(device, info, queue);
        if (*queue) {
            std::lock_guard lock(g_mutex);
            g_queues[*queue] = device;
            g_queueFamilies[*queue] = info->queueFamilyIndex;
        }
    }

    VkDevice deviceForQueue(VkQueue queue) {
        std::lock_guard lock(g_mutex);
        auto it = g_queues.find(queue);
        return it == g_queues.end() ? VK_NULL_HANDLE : it->second;
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookQueuePresent(
        VkQueue queue,
        const VkPresentInfoKHR* presentInfo
    ) {
        VkDevice device{};
        uint32_t queueFamily{UINT32_MAX};
        {
            std::lock_guard lock(g_mutex);
            auto it = g_queues.find(queue);
            if (it != g_queues.end())
                device = it->second;
            auto fit = g_queueFamilies.find(queue);
            if (fit != g_queueFamilies.end())
                queueFamily = fit->second;
        }
        auto* data = getDeviceData(device);
        if (!data || !data->fns.queuePresent)
            return VK_ERROR_INITIALIZATION_FAILED;

        return openfg_layer::present(
            data->fns, queue, queueFamily, presentInfo, data->fns.queuePresent);
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookQueueSubmit(
        VkQueue queue,
        uint32_t submitCount,
        const VkSubmitInfo* submits,
        VkFence fence
    ) {
        auto* data = getDeviceData(deviceForQueue(queue));
        if (!data || !data->fns.queueSubmit)
            return VK_ERROR_INITIALIZATION_FAILED;
        openfg_layer::OptionalQueueLock queueLock;
        return data->fns.queueSubmit(queue, submitCount, submits, fence);
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookQueueSubmit2(
        VkQueue queue,
        uint32_t submitCount,
        const VkSubmitInfo2* submits,
        VkFence fence
    ) {
        auto* data = getDeviceData(deviceForQueue(queue));
        if (!data || !data->fns.queueSubmit2)
            return VK_ERROR_INITIALIZATION_FAILED;
        openfg_layer::OptionalQueueLock queueLock;
        return data->fns.queueSubmit2(queue, submitCount, submits, fence);
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookQueueSubmit2KHR(
        VkQueue queue,
        uint32_t submitCount,
        const VkSubmitInfo2* submits,
        VkFence fence
    ) {
        auto* data = getDeviceData(deviceForQueue(queue));
        if (!data || !data->fns.queueSubmit2KHR)
            return VK_ERROR_INITIALIZATION_FAILED;
        openfg_layer::OptionalQueueLock queueLock;
        return data->fns.queueSubmit2KHR(queue, submitCount, submits, fence);
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookQueueWaitIdle(VkQueue queue) {
        const VkDevice device = deviceForQueue(queue);
        auto* data = getDeviceData(device);
        if (!data || !data->fns.queueWaitIdle)
            return VK_ERROR_INITIALIZATION_FAILED;
        openfg_layer::drainDevicePacing(device);
        openfg_layer::OptionalQueueLock queueLock;
        return data->fns.queueWaitIdle(queue);
    }

    VKAPI_ATTR VkResult VKAPI_CALL hookDeviceWaitIdle(VkDevice device) {
        auto* data = getDeviceData(device);
        if (!data || !data->fns.deviceWaitIdle)
            return VK_ERROR_INITIALIZATION_FAILED;
        openfg_layer::drainDevicePacing(device);
        openfg_layer::OptionalQueueLock queueLock;
        return data->fns.deviceWaitIdle(device);
    }

    void destroyHiddenDevice(VkDevice device) {
        std::vector<std::shared_ptr<HiddenSwapchain>> hidden;
        {
            std::lock_guard lock(g_mutex);
            for (auto it = g_hidden.begin(); it != g_hidden.end();) {
                if (it->second->fns.device == device) {
                    hidden.push_back(std::move(it->second));
                    it = g_hidden.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (hidden.empty())
            return;
        if (hidden.front()->fns.deviceWaitIdle)
            hidden.front()->fns.deviceWaitIdle(device);
        for (auto& state : hidden)
            destroyHiddenResources(*state);
    }

    VKAPI_ATTR void VKAPI_CALL hookDestroyDevice(
        VkDevice device,
        const VkAllocationCallbacks* allocator
    ) {
        destroyHiddenDevice(device);
        openfg_layer::destroyDevice(device);
        PFN_vkDestroyDevice destroy{};
        {
            std::lock_guard lock(g_mutex);
            auto it = g_devices.find(device);
            if (it != g_devices.end()) {
                destroy = reinterpret_cast<PFN_vkDestroyDevice>(
                    it->second.fns.gdpa(device, "vkDestroyDevice"));
                for (auto qit = g_queues.begin(); qit != g_queues.end();) {
                    if (qit->second == device) {
                        g_queueFamilies.erase(qit->first);
                        qit = g_queues.erase(qit);
                    } else {
                        ++qit;
                    }
                }
                g_devices.erase(it);
            }
        }
        if (destroy)
            destroy(device, allocator);
    }

    VKAPI_ATTR void VKAPI_CALL hookDestroyInstance(
        VkInstance instance,
        const VkAllocationCallbacks* allocator
    ) {
        PFN_vkDestroyInstance destroy{};
        {
            std::lock_guard lock(g_mutex);
            auto it = g_instances.find(instance);
            if (it != g_instances.end()) {
                destroy = it->second.destroyInstance;
                g_instances.erase(it);
            }
        }
        if (destroy)
            destroy(instance, allocator);
    }

    /* Dispatch */

    VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL layerGetDeviceProcAddr(
        VkDevice device,
        const char* name
    );

    VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL layerGetInstanceProcAddr(
        VkInstance instance,
        const char* name
    ) {
        if (!name)
            return nullptr;

        if (std::strcmp(name, "vkGetInstanceProcAddr") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(layerGetInstanceProcAddr);
        if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(layerGetDeviceProcAddr);
        if (std::strcmp(name, "vkCreateInstance") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookCreateInstance);
        if (std::strcmp(name, "vkCreateDevice") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookCreateDevice);
        if (std::strcmp(name, "vkDestroyInstance") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookDestroyInstance);

        if (instance == VK_NULL_HANDLE)
            return nullptr;

        auto* data = getInstanceData(instance);
        if (!data || !data->gipa)
            return nullptr;
        return data->gipa(instance, name);
    }

    VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL layerGetDeviceProcAddr(
        VkDevice device,
        const char* name
    ) {
        if (!name)
            return nullptr;

        if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(layerGetDeviceProcAddr);
        if (std::strcmp(name, "vkCreateSwapchainKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookCreateSwapchain);
        if (std::strcmp(name, "vkDestroySwapchainKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookDestroySwapchain);
        if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookGetSwapchainImagesKHR);
        if (std::strcmp(name, "vkAcquireNextImageKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookAcquireNextImageKHR);
        if (std::strcmp(name, "vkAcquireNextImage2KHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookAcquireNextImage2KHR);
        if (std::strcmp(name, "vkSetHdrMetadataEXT") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookSetHdrMetadata);
        if (std::strcmp(name, "vkQueuePresentKHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookQueuePresent);
        if (std::strcmp(name, "vkGetDeviceQueue") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookGetDeviceQueue);
        if (std::strcmp(name, "vkGetDeviceQueue2") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookGetDeviceQueue2);
        if (std::strcmp(name, "vkDestroyDevice") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(hookDestroyDevice);

        auto* data = getDeviceData(device);
        if (!data)
            return nullptr;
        if (std::strcmp(name, "vkQueueSubmit") == 0)
            return data->fns.queueSubmit
                ? reinterpret_cast<PFN_vkVoidFunction>(hookQueueSubmit) : nullptr;
        if (std::strcmp(name, "vkQueueSubmit2") == 0)
            return data->fns.queueSubmit2
                ? reinterpret_cast<PFN_vkVoidFunction>(hookQueueSubmit2) : nullptr;
        if (std::strcmp(name, "vkQueueSubmit2KHR") == 0)
            return data->fns.queueSubmit2KHR
                ? reinterpret_cast<PFN_vkVoidFunction>(hookQueueSubmit2KHR) : nullptr;
        if (std::strcmp(name, "vkQueueWaitIdle") == 0)
            return data->fns.queueWaitIdle
                ? reinterpret_cast<PFN_vkVoidFunction>(hookQueueWaitIdle) : nullptr;
        if (std::strcmp(name, "vkDeviceWaitIdle") == 0)
            return data->fns.deviceWaitIdle
                ? reinterpret_cast<PFN_vkVoidFunction>(hookDeviceWaitIdle) : nullptr;
        if (!data->fns.gdpa)
            return nullptr;
        return data->fns.gdpa(device, name);
    }

}

namespace openfg_layer {

bool pacedPresentRequested() {
    static const bool value = [] {
        const char* text = std::getenv("OPENFG_PACED_PRESENT");
        return text && *text && std::strcmp(text, "0") != 0;
    }();
    return value;
}

std::mutex& forwardQueueMutex() {
    static std::mutex mutex;
    return mutex;
}

OptionalQueueLock::OptionalQueueLock()
    : m_lock(forwardQueueMutex(), std::defer_lock) {
    if (pacedPresentRequested())
        m_lock.lock();
}

OptionalQueueLock::~OptionalQueueLock() = default;

bool takeReservedImage(VkSwapchainKHR swapchain, ReservedImage& out) {
    std::lock_guard lock(g_mutex);
    auto it = g_hidden.find(swapchain);
    if (it == g_hidden.end())
        return false;
    HiddenSwapchain& hidden = *it->second;
    for (size_t i = 0; i < hidden.hiddenHeld.size(); i++) {
        if (!hidden.hiddenHeld[i])
            continue;
        if (i < hidden.visibleCount)
            continue;
        const size_t slot = i - hidden.visibleCount;
        if (slot >= hidden.hiddenAcquire.size())
            continue;
        hidden.hiddenHeld[i] = false;
        out.index = static_cast<uint32_t>(i);
        out.acquireSemaphore = hidden.hiddenAcquire[slot];
        return true;
    }
    return false;
}

}

extern "C" __attribute__((visibility("default")))
VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(
    VkNegotiateLayerInterface* version
) {
    if (!version || version->loaderLayerInterfaceVersion < 2)
        return VK_ERROR_INITIALIZATION_FAILED;

    version->loaderLayerInterfaceVersion = 2;
    version->pfnGetInstanceProcAddr = layerGetInstanceProcAddr;
    version->pfnGetDeviceProcAddr = layerGetDeviceProcAddr;
    version->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}

extern "C" __attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(
    VkInstance instance,
    const char* name
) {
    return layerGetInstanceProcAddr(instance, name);
}

extern "C" __attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(
    VkDevice device,
    const char* name
) {
    return layerGetDeviceProcAddr(device, name);
}
