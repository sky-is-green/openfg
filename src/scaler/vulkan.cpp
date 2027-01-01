/* SPDX-License-Identifier: MIT */

#include "vulkan.hpp"

#include "vkutil/vkutil.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace openfg::scaler {
namespace {

    bool isPresentFamily(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physical,
        uint32_t family,
        vk::SurfaceKHR surface
    ) {
        if (!surface)
            return true;
        return physical.getSurfaceSupportKHR(family, surface, dld);
    }

} // namespace

std::unique_ptr<Runtime> createRuntime(
    const std::string& appName,
    std::span<const char* const> instanceExtensions,
    std::span<const char* const> deviceExtensions,
    const std::string& gpu,
    const SurfaceFactory& surfaceFactory,
    bool presentTiming
) {
    auto runtime = std::make_unique<Runtime>();
    runtime->dld.init();
    runtime->instance = vkutil::createInstance(
        runtime->dld, appName, vk::ApiVersion13, instanceExtensions);
    runtime->dld.init(*runtime->instance);

    vk::SurfaceKHR surface;
    if (surfaceFactory && !surfaceFactory(*runtime->instance, surface))
        throw std::runtime_error("cannot create a Vulkan surface");

    const std::string selector = gpu == "auto" ? std::string{} : gpu;
    runtime->physical = vkutil::findPhysicalDevice(
        runtime->dld, *runtime->instance, selector);

    const auto families =
        runtime->physical.getQueueFamilyProperties(runtime->dld);
    bool found{false};
    for (uint32_t index = 0; index < families.size(); index++) {
        const auto flags = families[index].queueFlags;
        if (!(flags & vk::QueueFlagBits::eGraphics) ||
            !(flags & vk::QueueFlagBits::eCompute))
            continue;
        if (!isPresentFamily(runtime->dld, runtime->physical, index, surface))
            continue;
        runtime->queueFamily = index;
        found = true;
        break;
    }
    if (!found) {
        if (surface)
            throw std::runtime_error(
                "no graphics/compute/present queue family on this GPU");
        throw std::runtime_error(
            "no graphics/compute queue family on this GPU");
    }
    uint32_t computeFamily = VK_QUEUE_FAMILY_IGNORED;
    for (uint32_t index = 0; index < families.size(); index++) {
        const auto flags = families[index].queueFlags;
        if (index == runtime->queueFamily || families[index].queueCount == 0)
            continue;
        if ((flags & vk::QueueFlagBits::eCompute) &&
            !(flags & vk::QueueFlagBits::eGraphics)) {
            computeFamily = index;
            break;
        }
    }

    std::vector<const char*> enabledDeviceExtensions;
    for (const char* name : deviceExtensions) {
        if (!vkutil::supportsExtension(runtime->dld, runtime->physical, name))
            throw std::runtime_error(
                std::string("device does not support ") + name);
        enabledDeviceExtensions.push_back(name);
    }

    vk::PhysicalDevicePresentIdFeaturesKHR presentIdFeature{};
    vk::PhysicalDevicePresentWaitFeaturesKHR presentWaitFeature{};
    if (presentTiming) {
        vk::PhysicalDevicePresentIdFeaturesKHR queriedId{};
        vk::PhysicalDevicePresentWaitFeaturesKHR queriedWait{};
        vk::PhysicalDeviceFeatures2 queriedFeatures{
            .pNext = &queriedId
        };
        queriedId.pNext = &queriedWait;
        runtime->physical.getFeatures2(&queriedFeatures, runtime->dld);
        if (!queriedId.presentId || !queriedWait.presentWait)
            throw std::runtime_error(
                "the GPU does not support present timing");
        presentIdFeature.presentId = true;
        presentWaitFeature.presentWait = true;
        presentIdFeature.pNext = &presentWaitFeature;
    }

    const auto properties = runtime->physical.getProperties(runtime->dld);
    const bool core12 = properties.apiVersion >= vk::ApiVersion12;
    vk::PhysicalDeviceShaderFloat16Int8Features queriedFloat16{};
    vk::PhysicalDevice16BitStorageFeatures queriedStorage16{};
    vk::PhysicalDeviceTimelineSemaphoreFeatures queriedTimeline{};
    if (core12) {
        vk::PhysicalDeviceFeatures2 queriedFeatures{
            .pNext = &queriedFloat16
        };
        queriedFloat16.pNext = &queriedStorage16;
        queriedStorage16.pNext = &queriedTimeline;
        runtime->physical.getFeatures2(&queriedFeatures, runtime->dld);
    }
    vk::PhysicalDeviceShaderFloat16Int8Features float16Feature{};
    vk::PhysicalDevice16BitStorageFeatures storage16Feature{};
    vk::PhysicalDeviceTimelineSemaphoreFeatures timelineFeature{};
    void* featureChain = presentTiming ? &presentIdFeature : nullptr;
    if (core12 && queriedTimeline.timelineSemaphore) {
        runtime->timelineSemaphore = true;
        timelineFeature.timelineSemaphore = true;
        timelineFeature.pNext = featureChain;
        featureChain = &timelineFeature;
    }
    if (core12 && queriedFloat16.shaderFloat16 &&
        queriedStorage16.storageBuffer16BitAccess) {
        runtime->shaderFloat16 = true;
        runtime->storage16 = true;
        float16Feature.shaderFloat16 = true;
        storage16Feature.storageBuffer16BitAccess = true;
        storage16Feature.pNext = featureChain;
        float16Feature.pNext = &storage16Feature;
        featureChain = &float16Feature;
    }

    const float priority{1.0F};
    const vk::DeviceQueueCreateInfo queueInfo{
        .queueFamilyIndex = runtime->queueFamily,
        .queueCount = 1,
        .pQueuePriorities = &priority
    };
    const vk::DeviceQueueCreateInfo computeQueueInfo{
        .queueFamilyIndex = computeFamily == VK_QUEUE_FAMILY_IGNORED
            ? runtime->queueFamily : computeFamily,
        .queueCount = 1,
        .pQueuePriorities = &priority
    };
    const std::array<vk::DeviceQueueCreateInfo, 2> queueInfos{{
        queueInfo, computeQueueInfo
    }};
    const bool hasComputeQueue =
        computeFamily != VK_QUEUE_FAMILY_IGNORED;
    const vk::DeviceCreateInfo deviceInfo{
        .pNext = featureChain,
        .queueCreateInfoCount = hasComputeQueue ? 2U : 1U,
        .pQueueCreateInfos = queueInfos.data(),
        .enabledExtensionCount =
            static_cast<uint32_t>(enabledDeviceExtensions.size()),
        .ppEnabledExtensionNames = enabledDeviceExtensions.data()
    };
    runtime->device =
        runtime->physical.createDeviceUnique(deviceInfo, nullptr, runtime->dld);
    runtime->dld.init(*runtime->device);
    runtime->queue = runtime->device->getQueue(
        runtime->queueFamily, 0, runtime->dld);
    if (hasComputeQueue) {
        runtime->computeQueueFamily = computeFamily;
        runtime->computeQueue = runtime->device->getQueue(
            computeFamily, 0, runtime->dld);
        runtime->asyncCompute = runtime->timelineSemaphore;
    }
    runtime->commandPool = vkutil::createCommandPool(
        runtime->dld, *runtime->device, runtime->queueFamily);

    runtime->deviceName = properties.deviceName.data();
    runtime->timestampPeriod =
        static_cast<float>(properties.limits.timestampPeriod);

    return runtime;
}

std::unique_ptr<Runtime> createBorrowedRuntime(const BorrowedDevice& borrowed)
{
    if (!borrowed.instance || !borrowed.physical || !borrowed.device ||
        !borrowed.queue)
        throw std::runtime_error("borrowed Vulkan device is incomplete");
    auto runtime = std::make_unique<Runtime>();
    runtime->dld.init();
    runtime->dld.init(borrowed.instance);
    runtime->dld.init(borrowed.device);
    runtime->physical = borrowed.physical;
    runtime->device = borrowed.device;
    runtime->queue = borrowed.queue;
    runtime->queueFamily = borrowed.queueFamily;
    runtime->computeQueue = borrowed.computeQueue ? borrowed.computeQueue
                                                  : borrowed.queue;
    runtime->computeQueueFamily = borrowed.computeQueue
        ? borrowed.computeQueueFamily : borrowed.queueFamily;
    runtime->asyncCompute = borrowed.asyncCompute && borrowed.computeQueue;
    runtime->shaderFloat16 = borrowed.shaderFloat16;
    runtime->storage16 = borrowed.storage16;
    runtime->timelineSemaphore = borrowed.timelineSemaphore;
    runtime->imageReadLayout = borrowed.generalImageLayout
        ? vk::ImageLayout::eGeneral
        : vk::ImageLayout::eShaderReadOnlyOptimal;
    runtime->commandPool = vkutil::createCommandPool(
        runtime->dld, *runtime->device, runtime->queueFamily);
    const auto properties = borrowed.physical.getProperties(runtime->dld);
    runtime->deviceName = properties.deviceName.data();
    runtime->timestampPeriod =
        static_cast<float>(properties.limits.timestampPeriod);
    return runtime;
}

bool readbackRgba8(
    Runtime& runtime,
    vk::Image image,
    vk::Extent2D extent,
    vk::ImageLayout currentLayout,
    std::string& data,
    std::string& error,
    vk::Semaphore waitSemaphore,
    uint64_t waitValue
) {
    const vk::DeviceSize size =
        static_cast<vk::DeviceSize>(extent.width) * extent.height * 4;
    auto [buffer, memory] = vkutil::createBuffer(
        runtime.dld, *runtime.device, runtime.physical,
        vk::BufferUsageFlagBits::eTransferDst, nullptr, size);
    auto pool = vkutil::createCommandPool(
        runtime.dld, *runtime.device, runtime.queueFamily);
    auto command = vkutil::createCommandBuffer(
        runtime.dld, *runtime.device, *pool);
    auto fence = vkutil::createFence(runtime.dld, *runtime.device);
    const bool generalLayout = currentLayout == vk::ImageLayout::eGeneral;

    const vk::ImageMemoryBarrier toTransfer{
        .srcAccessMask = generalLayout
            ? vk::AccessFlagBits::eMemoryRead |
                vk::AccessFlagBits::eMemoryWrite
            : vk::AccessFlags{vk::AccessFlagBits::eShaderRead},
        .dstAccessMask = vk::AccessFlagBits::eTransferRead,
        .oldLayout = currentLayout,
        .newLayout = vk::ImageLayout::eTransferSrcOptimal,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .image = image,
        .subresourceRange = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .levelCount = 1,
            .layerCount = 1
        }
    };
    const vk::BufferImageCopy region{
        .imageSubresource = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = 1
        },
        .imageExtent = { extent.width, extent.height, 1 }
    };

    command->begin({ .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
        runtime.dld);
    command->pipelineBarrier(
        generalLayout
            ? vk::PipelineStageFlags{vk::PipelineStageFlagBits::eAllCommands}
            : vk::PipelineStageFlags{vk::PipelineStageFlagBits::eFragmentShader},
        vk::PipelineStageFlagBits::eTransfer, {}, {}, {},
        { toTransfer }, runtime.dld);
    command->copyImageToBuffer(image,
        vk::ImageLayout::eTransferSrcOptimal, *buffer, { region },
        runtime.dld);
    const vk::ImageMemoryBarrier toSample{
        .srcAccessMask = vk::AccessFlagBits::eTransferRead,
        .dstAccessMask = vk::AccessFlagBits::eShaderRead,
        .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
        .newLayout = currentLayout,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .image = image,
        .subresourceRange = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .levelCount = 1,
            .layerCount = 1
        }
    };
    command->pipelineBarrier(
        vk::PipelineStageFlagBits::eTransfer,
        generalLayout
            ? vk::PipelineStageFlagBits::eComputeShader |
                vk::PipelineStageFlagBits::eFragmentShader
            : vk::PipelineStageFlags{vk::PipelineStageFlagBits::eFragmentShader},
        {}, {}, {}, { toSample }, runtime.dld);
    command->end(runtime.dld);

    vk::TimelineSemaphoreSubmitInfo timelineInfo{};
    vk::SubmitInfo submitInfo{
        .commandBufferCount = 1,
        .pCommandBuffers = &*command
    };
    if (waitSemaphore) {
        const vk::PipelineStageFlags waitStage =
            vk::PipelineStageFlagBits::eAllCommands;
        uint64_t waitValueMutable = waitValue;
        timelineInfo.waitSemaphoreValueCount = 1;
        timelineInfo.pWaitSemaphoreValues = &waitValueMutable;
        submitInfo.pNext = &timelineInfo;
        submitInfo.waitSemaphoreCount = 1;
        submitInfo.pWaitSemaphores = &waitSemaphore;
        submitInfo.pWaitDstStageMask = &waitStage;
    }
    runtime.queue.submit(submitInfo, *fence, runtime.dld);
    const auto result =
        runtime.device->waitForFences(*fence, true, UINT64_MAX, runtime.dld);
    if (result != vk::Result::eSuccess) {
        error = "readback fence wait failed";
        return false;
    }

    void* mapped{};
    if (runtime.device->mapMemory(*memory, 0, size, {}, &mapped, runtime.dld) !=
        vk::Result::eSuccess) {
        error = "cannot map readback buffer";
        return false;
    }
    data.assign(static_cast<const char*>(mapped), static_cast<size_t>(size));
    runtime.device->unmapMemory(*memory, runtime.dld);
    return true;
}

} // namespace openfg::scaler
