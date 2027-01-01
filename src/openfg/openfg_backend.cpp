/* SPDX-License-Identifier: MIT */

#include "openfg_backend.hpp"
#include "openfg.hpp"
#include "openfg_shaders.hpp"

#include "vkutil/vkutil.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <unistd.h>
#include <vector>
#include <vk>

using namespace openfg;

namespace {
    std::vector<uint32_t> loadSpirv(
        const std::filesystem::path& dir,
        std::string_view name
    ) {
        const std::filesystem::path path{dir / (std::string(name) + ".spv")};
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file.is_open())
            throw std::runtime_error("openfg: cannot open shader " + path.string());

        const auto size{static_cast<size_t>(file.tellg())};
        if (size == 0 || size % sizeof(uint32_t) != 0)
            throw std::runtime_error("openfg: invalid shader " + path.string());

        std::vector<uint32_t> words(size / sizeof(uint32_t));
        file.seekg(0, std::ios::beg);
        if (!file.read(reinterpret_cast<char*>(words.data()), static_cast<std::streamsize>(size)))
            throw std::runtime_error("openfg: cannot read shader " + path.string());
        return words;
    }

    bool supportsFfx(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev
    ) {
        vk::PhysicalDeviceSubgroupProperties subgroup{};
        vk::PhysicalDeviceProperties2 properties{
            .pNext = &subgroup
        };
        physdev.getProperties2(&properties, dld);

        constexpr vk::SubgroupFeatureFlags REQUIRED{
            vk::SubgroupFeatureFlagBits::eBasic |
            vk::SubgroupFeatureFlagBits::eArithmetic |
            vk::SubgroupFeatureFlagBits::eQuad
        };
        if ((subgroup.supportedStages & vk::ShaderStageFlagBits::eCompute) ==
            vk::ShaderStageFlags{})
            return false;
        if ((subgroup.supportedOperations & REQUIRED) != REQUIRED)
            return false;

        const auto supports = [&](vk::Format format, bool atomic) {
            const auto features{physdev.getFormatProperties(format, dld)
                .optimalTilingFeatures};
            constexpr vk::FormatFeatureFlags REQUIRED_FORMAT{
                vk::FormatFeatureFlagBits::eSampledImage |
                vk::FormatFeatureFlagBits::eStorageImage
            };
            if ((features & REQUIRED_FORMAT) != REQUIRED_FORMAT)
                return false;
            return !atomic ||
                static_cast<bool>(features & vk::FormatFeatureFlagBits::eStorageImageAtomic);
        };
        return supports(vk::Format::eR8Uint, false) &&
            supports(vk::Format::eR16G16Sint, false) &&
            supports(vk::Format::eR32Uint, true) &&
            supports(vk::Format::eR32Sfloat, false);
    }

    std::pair<vk::UniqueDevice, vk::Queue> createDevice(
        vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev,
        uint32_t qfi,
        bool crossGpu
    ) {
        std::vector<const char*> extensions{
            vk::KHRSynchronization2ExtensionName,
            vk::KHRExternalMemoryFdExtensionName,
            vk::KHRExternalSemaphoreFdExtensionName
        };
        if (crossGpu)
            extensions.push_back(vk::EXTExternalMemoryDmaBufExtensionName);
        if (crossGpu) {
            const char* tiling = std::getenv("OPENFG_CROSS_TILING");
            if (tiling && *tiling && std::strcmp(tiling, "linear") != 0)
                extensions.push_back(vk::EXTImageDrmFormatModifierExtensionName);
        }

        vk::PhysicalDeviceSynchronization2Features sync2Info{
            .synchronization2 = vk::True
        };
        const vk::PhysicalDeviceVulkan12Features vk12Info{
            .pNext = &sync2Info,
            .timelineSemaphore = vk::True
        };
        const char* int16Env = std::getenv("OPENFG_SAD_INT16");
        const bool wantInt16 = int16Env && *int16Env &&
            std::strcmp(int16Env, "0") != 0;
        vk::PhysicalDeviceFeatures enabledFeatures{};
        if (wantInt16 && physdev.getFeatures(dld).shaderInt16 == vk::True)
            enabledFeatures.shaderInt16 = vk::True;
        const bool hasEnabledFeatures =
            enabledFeatures.shaderInt16 == vk::True;

        const float queuePriority{1.0F};
        const vk::DeviceQueueCreateInfo queueInfo{
            .queueFamilyIndex = qfi,
            .queueCount = 1,
            .pQueuePriorities = &queuePriority
        };
        const vk::DeviceCreateInfo deviceInfo{
            .pNext = &vk12Info,
            .queueCreateInfoCount = 1,
            .pQueueCreateInfos = &queueInfo,
            .enabledExtensionCount = static_cast<uint32_t>(extensions.size()),
            .ppEnabledExtensionNames = extensions.data(),
            .pEnabledFeatures = hasEnabledFeatures ? &enabledFeatures : nullptr
        };
        auto device{physdev.createDeviceUnique(deviceInfo, nullptr, dld)};
        dld.init(*device);

        return { std::move(device), device->getQueue(qfi, 0, dld) };
    }

    bool crossModifierRequested() {
        const char* tiling = std::getenv("OPENFG_CROSS_TILING");
        return tiling && *tiling && std::strcmp(tiling, "linear") != 0;
    }

    uint64_t selectDrmModifier(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev,
        vk::Format format
    ) {
        if (const char* text = std::getenv("OPENFG_CROSS_MODIFIER");
            text && *text) {
            char* end = nullptr;
            const uint64_t value = std::strtoull(text, &end, 0);
            if (end != text && *end == '\0' && value != 0)
                return value;
        }
        vk::DrmFormatModifierPropertiesListEXT list{};
        vk::FormatProperties2 properties{ .pNext = &list };
        physdev.getFormatProperties2(format, &properties, dld);
        std::vector<vk::DrmFormatModifierPropertiesEXT> values(
            list.drmFormatModifierCount);
        list.pDrmFormatModifierProperties = values.data();
        physdev.getFormatProperties2(format, &properties, dld);
        constexpr vk::FormatFeatureFlags REQUIRED{
            vk::FormatFeatureFlagBits::eSampledImage |
            vk::FormatFeatureFlagBits::eStorageImage |
            vk::FormatFeatureFlagBits::eTransferSrc |
            vk::FormatFeatureFlagBits::eTransferDst
        };
        for (const auto& value : values) {
            if (value.drmFormatModifier == 0 ||
                value.drmFormatModifierPlaneCount != 1)
                continue;
            if ((value.drmFormatModifierTilingFeatures & REQUIRED) != REQUIRED)
                continue;
            return value.drmFormatModifier;
        }
        throw std::runtime_error(
            "openfg: no single-plane DRM modifier for the shared image");
    }

    std::pair<vk::UniqueImage, vk::UniqueDeviceMemory> createExternalImage(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev,
        const vk::Device& device,
        vk::Extent2D extent,
        vk::ImageUsageFlags usage,
        uint32_t layers,
        bool crossGpu,
        vk::Format format
    ) {
        vk::UniqueImage image;
        if (crossGpu && crossModifierRequested()) {
            const uint64_t modifier = selectDrmModifier(dld, physdev, format);
            const vk::ImageDrmFormatModifierListCreateInfoEXT modifierList{
                .drmFormatModifierCount = 1,
                .pDrmFormatModifiers = &modifier
            };
            const vk::ExternalMemoryImageCreateInfo external{
                .pNext = &modifierList,
                .handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT
            };
            const vk::ImageCreateInfo info{
                .pNext = &external,
                .imageType = vk::ImageType::e2D,
                .format = format,
                .extent = { extent.width, extent.height, 1 },
                .mipLevels = 1,
                .arrayLayers = layers,
                .samples = vk::SampleCountFlagBits::e1,
                .tiling = vk::ImageTiling::eDrmFormatModifierEXT,
                .usage = usage,
                .sharingMode = vk::SharingMode::eExclusive,
                .initialLayout = vk::ImageLayout::eUndefined
            };
            image = device.createImageUnique(info, nullptr, dld);
        } else {
            image = vkutil::createImage(
                dld, device, extent,
                format,
                layers, usage,
                crossGpu ? vkutil::ExternalMode::DmaBuf : vkutil::ExternalMode::OpaqueFd
            );
        }

        const auto requirements{device.getImageMemoryRequirements(*image, dld)};
        const vk::ExportMemoryAllocateInfo exportInfo{
            .handleTypes = crossGpu
                ? vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT
                : vk::ExternalMemoryHandleTypeFlagBits::eOpaqueFd
        };
        const vk::MemoryDedicatedAllocateInfo dedicatedInfo{
            .pNext = &exportInfo,
            .image = *image
        };

        vk::UniqueDeviceMemory memory;
        const char* memoryMode = std::getenv("OPENFG_CROSS_MEMORY");
        const bool systemMemory = crossGpu && memoryMode && *memoryMode &&
            (std::strcmp(memoryMode, "system") == 0 ||
             std::strcmp(memoryMode, "gtt") == 0 ||
             std::strcmp(memoryMode, "cached") == 0);
        if (systemMemory) {
            const auto memProps{physdev.getMemoryProperties(dld)};
            const bool wantCached = std::strcmp(memoryMode, "cached") == 0;
            std::optional<uint32_t> selected;
            std::optional<uint32_t> fallback;
            for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
                if ((requirements.memoryTypeBits & (1u << i)) == 0)
                    continue;
                const auto& type{memProps.memoryTypes.at(i)};
                const auto flags = type.propertyFlags;
                if (!(flags & vk::MemoryPropertyFlagBits::eHostVisible))
                    continue;
                const auto heapFlags =
                    memProps.memoryHeaps.at(type.heapIndex).flags;
                if (heapFlags & vk::MemoryHeapFlagBits::eDeviceLocal)
                    continue; // system/GTT heap only
                if (!fallback)
                    fallback = i;
                if (wantCached &&
                    (flags & vk::MemoryPropertyFlagBits::eHostCached))
                    selected = i;
                if (!wantCached && !selected)
                    selected = i;
            }
            if (!selected)
                selected = fallback;
            if (!selected)
                throw std::runtime_error(
                    "openfg: no system memory type for the shared image");
            const vk::MemoryAllocateInfo allocInfo{
                .pNext = &dedicatedInfo,
                .allocationSize = requirements.size,
                .memoryTypeIndex = *selected
            };
            memory = device.allocateMemoryUnique(allocInfo, nullptr, dld);
        } else {
            memory = vkutil::allocateMemory(
                dld, device, physdev,
                requirements.size,
                requirements.memoryTypeBits,
                false,
                &dedicatedInfo
            );
        }
        device.bindImageMemory(*image, *memory, 0, dld);

        return { std::move(image), std::move(memory) };
    }

    std::pair<vk::UniqueImage, vk::UniqueDeviceMemory> createInternalImage(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev,
        const vk::Device& device,
        vk::Extent2D extent,
        vk::Format format,
        uint32_t layers,
        vk::ImageUsageFlags usage
    ) {
        auto image{vkutil::createImage(
            dld, device, extent, format, layers, usage,
            vkutil::ExternalMode::None, vk::ImageLayout::eGeneral
        )};
        const auto requirements{device.getImageMemoryRequirements(*image, dld)};
        auto memory{vkutil::allocateMemory(
            dld, device, physdev,
            requirements.size,
            requirements.memoryTypeBits,
            false
        )};
        device.bindImageMemory(*image, *memory, 0, dld);
        return { std::move(image), std::move(memory) };
    }

    std::pair<vk::UniqueImage, vk::UniqueDeviceMemory> importDmaBufImage(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev,
        const vk::Device& device,
        vk::Extent2D extent,
        vk::Format format,
        uint32_t layers,
        vk::ImageUsageFlags usage,
        int fd
    ) {
        const vk::ExternalMemoryImageCreateInfo external{
            .handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT
        };
        const vk::ImageCreateInfo info{
            .pNext = &external,
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = { extent.width, extent.height, 1 },
            .mipLevels = 1,
            .arrayLayers = layers,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eLinear,
            .usage = usage,
            .sharingMode = vk::SharingMode::eExclusive,
            .initialLayout = vk::ImageLayout::eUndefined
        };
        vk::UniqueImage image;
        try {
            image = device.createImageUnique(info, nullptr, dld);
        } catch (...) {
            ::close(fd);
            throw;
        }
        const auto requirements{device.getImageMemoryRequirements(*image, dld)};
        uint32_t typeBits = requirements.memoryTypeBits;
        try {
            const auto properties = device.getMemoryFdPropertiesKHR(
                vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, fd, dld);
            typeBits &= properties.memoryTypeBits;
        } catch (...) {
            ::close(fd);
            throw;
        }
        if (typeBits == 0) {
            ::close(fd);
            throw std::runtime_error(
                "openfg: no compatible memory type for imported DMA-BUF");
        }

        VkMemoryDedicatedAllocateInfo dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.image = static_cast<VkImage>(*image);
        VkImportMemoryFdInfoKHR import{};
        import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
        import.pNext = &dedicated;
        import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        import.fd = fd;

        vk::UniqueDeviceMemory memory;
        try {
            memory = vkutil::allocateMemory(
                dld, device, physdev,
                requirements.size, typeBits, false, &import);
        } catch (...) {
            ::close(fd);
            throw;
        }
        device.bindImageMemory(*image, *memory, 0, dld);
        return { std::move(image), std::move(memory) };
    }

    void pullImageBarrier(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::CommandBuffer& cmd,
        vk::Image image,
        vk::ImageLayout oldLayout,
        vk::ImageLayout newLayout,
        vk::AccessFlags srcAccess,
        vk::AccessFlags dstAccess,
        uint32_t baseLayer,
        uint32_t layerCount
    ) {
        const vk::ImageMemoryBarrier barrier{
            .srcAccessMask = srcAccess,
            .dstAccessMask = dstAccess,
            .oldLayout = oldLayout,
            .newLayout = newLayout,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = image,
            .subresourceRange = {
                vk::ImageAspectFlagBits::eColor, 0, 1, baseLayer, layerCount
            }
        };
        cmd.pipelineBarrier(
            vk::PipelineStageFlagBits::eAllCommands,
            vk::PipelineStageFlagBits::eAllCommands,
            {}, {}, {}, { barrier }, dld);
    }
}

struct Instance::Impl {
    struct Vk {
        std::unique_ptr<vk::detail::DispatchLoaderDynamic> dld;
        vk::UniqueInstance instance;
        vk::PhysicalDevice physdev;
        vk::UniqueDevice device;
        vk::Queue queue;
        uint32_t qfi{};
        bool leakInstance{false};
    } vk;

    std::filesystem::path shaderDir;
    bool crossGpu{false};
    std::function<void(const std::string&)> logCallback;
};

Instance::Instance(
    const std::string& deviceId,
    const std::filesystem::path& shaderDir,
    bool crossGpu,
    bool leakInstance,
    std::function<void(const std::string&)> logCallback
) {
    auto dld{std::make_unique<vk::detail::DispatchLoaderDynamic>()};
    auto instance{vkutil::createInstance(
        *dld,
        "openfg",
        vk::ApiVersion12
    )};
    auto physdev{vkutil::findPhysicalDevice(*dld, *instance, deviceId)};
    const uint32_t qfi{vkutil::findQueueFamilyIndex(
        *dld, physdev, vk::QueueFlagBits::eCompute
    )};

    auto [device, queue] = createDevice(*dld, physdev, qfi, crossGpu);

    this->m_impl = std::make_unique<Impl>(Impl{
        .vk = {
            .dld = std::move(dld),
            .instance = std::move(instance),
            .physdev = physdev,
            .device = std::move(device),
            .queue = queue,
            .qfi = qfi,
            .leakInstance = leakInstance
        },
        .shaderDir = shaderDir,
        .crossGpu = crossGpu,
        .logCallback = std::move(logCallback)
    });

    if (this->m_impl->logCallback)
        this->m_impl->logCallback("openfg: backend initialized on " + deviceId);
}

struct Context::Impl {
    const Instance::Impl* instance{};
    std::unique_ptr<openfg::Interpolator> interpolator;
    Generator generator{Generator::Flow};
    vk::Extent2D extent{};

    vk::UniqueImage sourceImage;
    vk::UniqueDeviceMemory sourceMemory;
    vk::UniqueImage destinationImage;
    vk::UniqueDeviceMemory destinationMemory;
    bool pullMode{false};
    vk::UniqueImage transportSource;
    vk::UniqueDeviceMemory transportSourceMemory;
    vk::UniqueImage transportDestination;
    vk::UniqueDeviceMemory transportDestinationMemory;
    std::array<int64_t, 2> syncedLayerIteration{-1, -1};
    bool transportSetup{false};

    std::pair<vk::UniqueSemaphore, uint64_t> syncSemaphore;
    std::pair<vk::UniqueSemaphore, uint64_t> internalSemaphore;
    std::pair<vk::UniqueFence, bool> fence;

    vk::UniqueCommandPool pool;
    vk::UniqueCommandBuffer analyzeCmdbuf;
    std::array<vk::UniqueCommandBuffer, 4> generateCmdbufs{};

    uint32_t iteration{};
    uint32_t total{};
    uint32_t index{};
    uint32_t layerA{};
    uint32_t layerB{};
    bool firstIteration{true};
};

Context::Context(
    const Instance& instance,
    uint32_t width,
    uint32_t height,
    bool performanceMode,
    bool videoSafe,
    vk::Format colorFormat,
    Generator generator,
    HdrTransfer hdrTransfer,
    PullFds pull
) {
    const auto& vk{instance.m_impl->vk};
    const vk::Extent2D extent{width, height};
    const bool pullMode = pull.sourceFd >= 0 && pull.destinationFd >= 0;
    if ((pull.sourceFd >= 0) != (pull.destinationFd >= 0)) {
        if (pull.sourceFd >= 0) ::close(pull.sourceFd);
        if (pull.destinationFd >= 0) ::close(pull.destinationFd);
        throw std::runtime_error(
            "openfg: pull transport requires both image descriptors");
    }
    if (pullMode && !instance.m_impl->crossGpu) {
        ::close(pull.sourceFd);
        ::close(pull.destinationFd);
        throw std::runtime_error(
            "openfg: pull transport requires cross-GPU mode");
    }
    int pendingSourceFd = pull.sourceFd;
    int pendingDestFd = pull.destinationFd;
    struct FdGuard {
        int* source;
        int* destination;
        ~FdGuard() {
            if (*source >= 0) ::close(*source);
            if (*destination >= 0) ::close(*destination);
        }
    } fdGuard{&pendingSourceFd, &pendingDestFd};

    if (generator == Generator::Ffx && !supportsFfx(*vk.dld, vk.physdev)) {
        generator = Generator::Flow;
        if (instance.m_impl->logCallback) {
            instance.m_impl->logCallback(
                "openfg: FidelityFX optical flow is unsupported on this device; "
                "falling back to flow");
        }
    }

    vk::UniqueImage sourceImage;
    vk::UniqueDeviceMemory sourceMemory;
    vk::UniqueImage destinationImage;
    vk::UniqueDeviceMemory destinationMemory;
    vk::UniqueImage transportSource;
    vk::UniqueDeviceMemory transportSourceMemory;
    vk::UniqueImage transportDestination;
    vk::UniqueDeviceMemory transportDestinationMemory;
    if (pullMode) {
        std::tie(sourceImage, sourceMemory) = createInternalImage(
            *vk.dld, vk.physdev, *vk.device, extent, colorFormat, 2,
            vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferDst);
        std::tie(destinationImage, destinationMemory) = createInternalImage(
            *vk.dld, vk.physdev, *vk.device, extent, colorFormat,
            openfg::kMaxInterpolatedFrames,
            vk::ImageUsageFlagBits::eStorage |
                vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferSrc);
        const int sourceFd = pendingSourceFd;
        pendingSourceFd = -1;
        std::tie(transportSource, transportSourceMemory) = importDmaBufImage(
            *vk.dld, vk.physdev, *vk.device, extent, colorFormat, 2,
            vk::ImageUsageFlagBits::eTransferSrc, sourceFd);
        const int destinationFd = pendingDestFd;
        pendingDestFd = -1;
        std::tie(transportDestination, transportDestinationMemory) =
            importDmaBufImage(
                *vk.dld, vk.physdev, *vk.device, extent, colorFormat,
                openfg::kMaxInterpolatedFrames,
                vk::ImageUsageFlagBits::eTransferDst, destinationFd);
    } else {
        std::tie(sourceImage, sourceMemory) = createExternalImage(
            *vk.dld, vk.physdev, *vk.device, extent,
            vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferDst,
            2, instance.m_impl->crossGpu, colorFormat
        );
        std::tie(destinationImage, destinationMemory) = createExternalImage(
            *vk.dld, vk.physdev, *vk.device, extent,
            vk::ImageUsageFlagBits::eStorage |
                vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferSrc,
            openfg::kMaxInterpolatedFrames,
            instance.m_impl->crossGpu, colorFormat
        );
    }

    const auto shaderDir{instance.m_impl->shaderDir};
    auto interpolator{std::make_unique<openfg::Interpolator>(
        *vk.dld,
        vk.physdev,
        *vk.device,
        extent,
        *sourceImage,
        *destinationImage,
        [shaderDir](std::string_view name) {
            if (!shaderDir.empty())
                return loadSpirv(shaderDir, name);

            const auto shader{openfg::embeddedShader(name)};
            if (shader.empty())
                throw std::runtime_error(
                    "openfg: missing embedded shader '" + std::string(name) + "'");
            return std::vector<uint32_t>(shader.begin(), shader.end());
        },
        performanceMode,
        videoSafe,
        colorFormat,
        generator,
        hdrTransfer
    )};

    auto pool{vkutil::createCommandPool(*vk.dld, *vk.device, vk.qfi, true)};
    auto analyze{vkutil::createCommandBuffer(*vk.dld, *vk.device, *pool)};
    std::array<vk::UniqueCommandBuffer, 4> generate{};
    for (auto& cmdbuf : generate)
        cmdbuf = vkutil::createCommandBuffer(*vk.dld, *vk.device, *pool);

    if (pullMode) {
        auto setup{vkutil::createCommandBuffer(*vk.dld, *vk.device, *pool)};
        auto setupFence{vkutil::createFence(*vk.dld, *vk.device)};
        setup->begin(
            { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit }, *vk.dld);
        pullImageBarrier(*vk.dld, *setup, *transportSource,
            vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            {}, {}, 0, 2);
        pullImageBarrier(*vk.dld, *setup, *transportDestination,
            vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            {}, {}, 0, openfg::kMaxInterpolatedFrames);
        setup->end(*vk.dld);
        vk.queue.submit({{
            .commandBufferCount = 1,
            .pCommandBuffers = &*setup
        }}, *setupFence, *vk.dld);
        if (vk.device->waitForFences(*setupFence, true, UINT64_MAX, *vk.dld) !=
            vk::Result::eSuccess)
            throw std::runtime_error(
                "openfg: failed waiting for transport image setup");
    }

    this->m_impl = std::make_unique<Impl>(Impl{
        .instance = instance.m_impl.get(),
        .interpolator = std::move(interpolator),
        .generator = generator,
        .extent = extent,
        .sourceImage = std::move(sourceImage),
        .sourceMemory = std::move(sourceMemory),
        .destinationImage = std::move(destinationImage),
        .destinationMemory = std::move(destinationMemory),
        .pullMode = pullMode,
        .transportSource = std::move(transportSource),
        .transportSourceMemory = std::move(transportSourceMemory),
        .transportDestination = std::move(transportDestination),
        .transportDestinationMemory = std::move(transportDestinationMemory),
        .syncSemaphore = {
            vkutil::createSemaphore(*vk.dld, *vk.device, true, true), 0
        },
        .internalSemaphore = {
            vkutil::createSemaphore(*vk.dld, *vk.device, true), 0
        },
        .fence = {
            vkutil::createFence(*vk.dld, *vk.device), false
        },
        .pool = std::move(pool),
        .analyzeCmdbuf = std::move(analyze),
        .generateCmdbufs = std::move(generate)
    });
}

FileDescriptors Context::exportFds() const {
    const auto& vk{this->m_impl->instance->vk};
    const auto mode{this->m_impl->instance->crossGpu
        ? vkutil::ExternalMode::DmaBuf
        : vkutil::ExternalMode::OpaqueFd};

    return {
        .sourceFd = this->m_impl->pullMode ? -1 : vkutil::exportMemoryFd(
            *vk.dld, *vk.device, *this->m_impl->sourceMemory, mode),
        .destinationFd = this->m_impl->pullMode ? -1 : vkutil::exportMemoryFd(
            *vk.dld, *vk.device, *this->m_impl->destinationMemory, mode),
        .syncFd = vkutil::exportSemaphoreFd(
            *vk.dld, *vk.device, *this->m_impl->syncSemaphore.first)
    };
}

void Context::dispatch(uint32_t total, bool unsignaled) {
    auto& ctx{*this->m_impl};
    const auto& vk{ctx.instance->vk};

    if (ctx.firstIteration) {
        ctx.firstIteration = false;
        ctx.iteration = 0;
    } else {
        ctx.iteration++;
    }
    // dispatch(0) leaves nothing to wait for.
    if (ctx.fence.second) {
        const auto result{vk.device->waitForFences(
            *ctx.fence.first, true, UINT64_MAX, *vk.dld)};
        if (result != vk::Result::eSuccess)
            throw std::runtime_error("openfg: failed waiting for previous frame");
        vk.device->resetFences(*ctx.fence.first, *vk.dld);
        ctx.fence.second = false;
    }

    ctx.layerB = ctx.iteration % 2;
    ctx.layerA = ctx.iteration == 0 ? ctx.layerB : (ctx.iteration + 1) % 2;

    ctx.total = total;
    ctx.index = 0;
    if (total == 0) {
        ctx.syncSemaphore.second++;
        return;
    }

    ctx.analyzeCmdbuf->reset({}, *vk.dld);
    ctx.analyzeCmdbuf->begin(
        { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit }, *vk.dld);
    if (ctx.pullMode) {
        std::array<int64_t, 2> needed{-1, -1};
        if (ctx.iteration == 0) {
            needed[0] = 0;
        } else {
            needed[ctx.layerB] = static_cast<int64_t>(ctx.iteration);
            needed[ctx.layerA] = static_cast<int64_t>(ctx.iteration) - 1;
        }
        bool copied{false};
        for (uint32_t layer = 0; layer < 2; layer++) {
            if (needed[layer] < 0 ||
                ctx.syncedLayerIteration[layer] == needed[layer])
                continue;
            pullImageBarrier(*vk.dld, *ctx.analyzeCmdbuf,
                *ctx.transportSource, vk::ImageLayout::eGeneral,
                vk::ImageLayout::eGeneral, {},
                vk::AccessFlagBits::eTransferRead, layer, 1);
            pullImageBarrier(*vk.dld, *ctx.analyzeCmdbuf,
                *ctx.sourceImage, vk::ImageLayout::eGeneral,
                vk::ImageLayout::eGeneral, {},
                vk::AccessFlagBits::eTransferWrite, layer, 1);
            const vk::ImageCopy region{
                .srcSubresource = {
                    vk::ImageAspectFlagBits::eColor, 0, layer, 1
                },
                .srcOffset = { 0, 0, 0 },
                .dstSubresource = {
                    vk::ImageAspectFlagBits::eColor, 0, layer, 1
                },
                .dstOffset = { 0, 0, 0 },
                .extent = { ctx.extent.width, ctx.extent.height, 1 }
            };
            ctx.analyzeCmdbuf->copyImage(*ctx.transportSource,
                vk::ImageLayout::eGeneral, *ctx.sourceImage,
                vk::ImageLayout::eGeneral, { region }, *vk.dld);
            ctx.syncedLayerIteration[layer] = needed[layer];
            copied = true;
        }
        if (copied) {
            const vk::MemoryBarrier copyBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                .dstAccessMask = vk::AccessFlagBits::eShaderRead |
                    vk::AccessFlagBits::eShaderWrite
            };
            ctx.analyzeCmdbuf->pipelineBarrier(
                vk::PipelineStageFlagBits::eTransfer,
                vk::PipelineStageFlagBits::eComputeShader,
                {}, { copyBarrier }, {}, {}, *vk.dld);
        }
    }
    if (ctx.generator == Generator::Flow ||
        ctx.generator == Generator::Ffx)
        ctx.interpolator->analyze(*ctx.analyzeCmdbuf, ctx.layerA, ctx.layerB);
    ctx.analyzeCmdbuf->end(*vk.dld);

    auto& sync{ctx.syncSemaphore};
    auto& internal{ctx.internalSemaphore};
    sync.second++;
    internal.second++;

    const vk::TimelineSemaphoreSubmitInfo timelineInfo{
        .waitSemaphoreValueCount = unsignaled ? 0U : 1U,
        .pWaitSemaphoreValues = &sync.second,
        .signalSemaphoreValueCount = 1,
        .pSignalSemaphoreValues = &internal.second
    };
    const vk::PipelineStageFlags waitStage{vk::PipelineStageFlagBits::eTopOfPipe};

    vk.queue.submit(
        {{
            .pNext = &timelineInfo,
            .waitSemaphoreCount = timelineInfo.waitSemaphoreValueCount,
            .pWaitSemaphores = &*sync.first,
            .pWaitDstStageMask = &waitStage,
            .commandBufferCount = 1U,
            .pCommandBuffers = &*ctx.analyzeCmdbuf,
            .signalSemaphoreCount = 1,
            .pSignalSemaphores = &*internal.first
        }},
        nullptr,
        *vk.dld
    );
}

void Context::acquire(bool unsignaled) {
    auto& ctx{*this->m_impl};
    const auto& vk{ctx.instance->vk};

    if (ctx.total == 0 || ctx.index >= ctx.total)
        throw std::runtime_error("openfg: no more frames to acquire");

    const float t{static_cast<float>(ctx.index + 1) /
        static_cast<float>(ctx.total + 1)};

    auto& generate{*ctx.generateCmdbufs.at(ctx.index)};
    generate.reset({}, *vk.dld);
    generate.begin(
        { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit }, *vk.dld);
    ctx.interpolator->generate(
        generate, ctx.layerA, ctx.layerB, t, 0, ctx.index);
    if (ctx.pullMode) {
        pullImageBarrier(*vk.dld, generate, *ctx.destinationImage,
            vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits::eShaderWrite,
            vk::AccessFlagBits::eTransferRead, ctx.index, 1);
        pullImageBarrier(*vk.dld, generate, *ctx.transportDestination,
            vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral, {},
            vk::AccessFlagBits::eTransferWrite, ctx.index, 1);
        const vk::ImageCopy region{
            .srcSubresource = {
                vk::ImageAspectFlagBits::eColor, 0, ctx.index, 1
            },
            .srcOffset = { 0, 0, 0 },
            .dstSubresource = {
                vk::ImageAspectFlagBits::eColor, 0, ctx.index, 1
            },
            .dstOffset = { 0, 0, 0 },
            .extent = { ctx.extent.width, ctx.extent.height, 1 }
        };
        generate.copyImage(*ctx.destinationImage,
            vk::ImageLayout::eGeneral, *ctx.transportDestination,
            vk::ImageLayout::eGeneral, { region }, *vk.dld);
        const vk::MemoryBarrier outBarrier{
            .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
            .dstAccessMask = vk::AccessFlagBits::eMemoryRead
        };
        generate.pipelineBarrier(
            vk::PipelineStageFlagBits::eTransfer,
            vk::PipelineStageFlagBits::eAllCommands,
            {}, { outBarrier }, {}, {}, *vk.dld);
    }
    generate.end(*vk.dld);

    auto& sync{ctx.syncSemaphore};
    auto& internal{ctx.internalSemaphore};

    const uint64_t waitValue{internal.second};
    sync.second++;
    const uint64_t signalValue{sync.second};

    const vk::TimelineSemaphoreSubmitInfo timelineInfo{
        .waitSemaphoreValueCount = 1,
        .pWaitSemaphoreValues = &waitValue,
        .signalSemaphoreValueCount = unsignaled ? 0U : 1U,
        .pSignalSemaphoreValues = &signalValue
    };
    const vk::PipelineStageFlags waitStage{vk::PipelineStageFlagBits::eTopOfPipe};

    vk.queue.submit(
        {{
            .pNext = &timelineInfo,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores = &*internal.first,
            .pWaitDstStageMask = &waitStage,
            .commandBufferCount = 1,
            .pCommandBuffers = &generate,
            .signalSemaphoreCount = unsignaled ? 0U : 1U,
            .pSignalSemaphores = &*sync.first
        }},
        ctx.index == (ctx.total - 1) ? *ctx.fence.first : nullptr,
        *vk.dld
    );

    if (ctx.index == (ctx.total - 1))
        ctx.fence.second = true;

    ctx.index++;
}

void Context::idle() {
    if (!this->m_impl->fence.second)
        return;

    auto& ctx{*this->m_impl};
    const auto& vk{ctx.instance->vk};
    if (vk.device->waitForFences(*ctx.fence.first, true, UINT64_MAX, *vk.dld)
            != vk::Result::eSuccess)
        throw std::runtime_error("openfg: failed to idle");
}

Context::~Context() {
    try {
        this->idle();
    } catch (...) { // NOLINT
    }
}

Instance::~Instance() {
    if (!this->m_impl->vk.leakInstance) {
        try {
            this->m_impl->vk.device->waitIdle(*this->m_impl->vk.dld);
        } catch (...) { // NOLINT
        }
        return;
    }

    try {
        new std::unique_ptr<vk::detail::DispatchLoaderDynamic>(
            std::move(this->m_impl->vk.dld));
        new vk::UniqueDevice(std::move(this->m_impl->vk.device));
        new vk::UniqueInstance(std::move(this->m_impl->vk.instance));
    } catch (...) { // NOLINT
        if (!this->m_impl->logCallback)
            return;
        this->m_impl->logCallback("openfg: failed to leak Vulkan instance");
    }
}
