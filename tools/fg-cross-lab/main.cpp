/* SPDX-License-Identifier: MIT */

// fg-cross-lab: cross-GPU / DMA-BUF transport benchmark for the OpenFG
// backend. It mirrors the layer's image import and present-copy protocol so
// different transport setups can be compared without a swapchain or a game.

#include "openfg_backend.hpp"
#include "vkutil/vkutil.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>
#include <vk>

#include <getopt.h>

namespace {

    struct Options {
        std::string localGpu;
        std::string genGpu;
        uint32_t width{2560};
        uint32_t height{1440};
        uint32_t frames{120};
        uint32_t warmup{20};
        uint32_t multiplier{2};
        std::string generator{"ffx"};
        bool performance{false};
        bool videoSafe{false};
        std::string format{"rgba8"};
        std::string mode{"full"};
        std::string copyMethod{"blit"};
        std::string tiling{"linear"};
        std::string memory{"device"};
        std::string transport{"push"};
        uint64_t modifier{0};
        bool forceCross{false};
        std::filesystem::path out;
    };

    void usage(const char* prog) {
        std::cerr <<
R"(fg-cross-lab: measure same-GPU and cross-GPU frame transport

USAGE:
    )" << prog << R"( [options]

OPTIONS:
    --local-gpu <ID>     Frame/display-side device (default: auto)
    --gen-gpu <ID>       Generator device (default: auto)
    -w, --width <N>      Frame width (default: 2560)
    -h, --height <N>     Frame height (default: 1440)
    -n, --frames <N>     Measured real-frame iterations (default: 120)
    --warmup <N>         Warmup real-frame iterations (default: 20)
    --multiplier <N>     2, 3 or 4 generated frames per real frame
                         (default: 2)
    --generator <NAME>   flow, ffx, blend or hold (default: ffx)
    --performance        Half-resolution generator mode
    --video-safe         Enable generator cut guard
    --format <NAME>      rgba8 or rgba16f (default: rgba8)
    --mode <NAME>        full or transport (default: full)
    --copy <NAME>        blit or copy (default: blit)
    --tiling <NAME>      linear or modifier (DRM format modifier, cross only)
    --modifier <HEX>     Explicit DRM format modifier (implies --tiling modifier)
    --memory <NAME>      device, system or cached generator allocation
    --transport <NAME>   push (default) or pull (display-owned DMA-BUF images)
    --force-cross        Use the DMA-BUF path even on one GPU
    --out <PATH>         Write the last generated RGBA8 frame
)";
    }

    std::string pciAddress(
        const vk::PhysicalDevice& physdev,
        const vk::detail::DispatchLoaderDynamic& dld,
        const std::string& fallback
    ) {
        if (!vkutil::supportsExtension(dld, physdev,
                vk::EXTPciBusInfoExtensionName))
            return fallback;
        vk::PhysicalDevicePCIBusInfoPropertiesEXT pci{};
        vk::PhysicalDeviceProperties2 props{ .pNext = &pci };
        physdev.getProperties2(&props, dld);
        if (!(pci.pciDomain || pci.pciBus || pci.pciDevice || pci.pciFunction))
            return fallback;
        char buffer[64]{};
        std::snprintf(buffer, sizeof(buffer), "%04x:%02x:%02x.%x",
            pci.pciDomain, pci.pciBus, pci.pciDevice, pci.pciFunction);
        return buffer;
    }

    struct LocalImage {
        vk::UniqueImage image;
        vk::UniqueDeviceMemory memory;
        uint32_t memoryType{};
        bool deviceLocal{};
    };

    uint32_t chooseMemoryType(
        const vk::PhysicalDevice& physdev,
        const vk::detail::DispatchLoaderDynamic& dld,
        uint32_t bits,
        bool& deviceLocal
    ) {
        const auto props{physdev.getMemoryProperties(dld)};
        int fallback{-1};
        deviceLocal = false;
        for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
            if ((bits & (1u << i)) == 0)
                continue;
            if (props.memoryTypes[i].propertyFlags &
                vk::MemoryPropertyFlagBits::eDeviceLocal) {
                deviceLocal = true;
                return i;
            }
            if (fallback < 0)
                fallback = static_cast<int>(i);
        }
        return fallback < 0 ? 0u : static_cast<uint32_t>(fallback);
    }

    LocalImage createLocalImage(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev,
        const vk::Device& device,
        vk::Extent2D extent,
        vk::Format format,
        vk::ImageUsageFlags usage
    ) {
        const vk::ImageCreateInfo info{
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = { extent.width, extent.height, 1 },
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = usage,
            .sharingMode = vk::SharingMode::eExclusive,
            .initialLayout = vk::ImageLayout::eUndefined
        };
        LocalImage result{};
        result.image = device.createImageUnique(info, nullptr, dld);
        const auto requirements{device.getImageMemoryRequirements(
            *result.image, dld)};
        result.memory = vkutil::allocateMemory(
            dld, device, physdev,
            requirements.size, requirements.memoryTypeBits, false);
        device.bindImageMemory(*result.image, *result.memory, 0, dld);
        return result;
    }

    struct ExportedImage {
        LocalImage local;
        int fd{-1};
    };

    ExportedImage createExportableImage(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev,
        const vk::Device& device,
        vk::Extent2D extent,
        vk::Format format,
        uint32_t layers,
        vk::ImageUsageFlags usage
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
        ExportedImage result{};
        result.local.image = device.createImageUnique(info, nullptr, dld);
        const auto requirements{device.getImageMemoryRequirements(
            *result.local.image, dld)};
        const vk::ExportMemoryAllocateInfo exportInfo{
            .handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT
        };
        const vk::MemoryDedicatedAllocateInfo dedicated{
            .pNext = &exportInfo,
            .image = *result.local.image
        };
        bool deviceLocal{};
        result.local.memoryType = chooseMemoryType(
            physdev, dld, requirements.memoryTypeBits, deviceLocal);
        result.local.deviceLocal = deviceLocal;
        const vk::MemoryAllocateInfo alloc{
            .pNext = &dedicated,
            .allocationSize = requirements.size,
            .memoryTypeIndex = result.local.memoryType
        };
        result.local.memory = device.allocateMemoryUnique(alloc, nullptr, dld);
        device.bindImageMemory(*result.local.image, *result.local.memory, 0, dld);
        result.fd = device.getMemoryFdKHR(vk::MemoryGetFdInfoKHR{
            .memory = *result.local.memory,
            .handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT
        }, dld);
        if (result.fd < 0)
            throw std::runtime_error("failed to export DMA-BUF descriptor");
        return result;
    }

    LocalImage importImage(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev,
        const vk::Device& device,
        vk::Extent2D extent,
        vk::Format format,
        uint32_t layers,
        bool destination,
        bool crossGpu,
        uint64_t drmModifier,
        int fd
    ) {
        const vk::ExternalMemoryHandleTypeFlagBits handleType = crossGpu
            ? vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT
            : vk::ExternalMemoryHandleTypeFlagBits::eOpaqueFd;
        const vk::ImageUsageFlags usage = destination
            ? vk::ImageUsageFlagBits::eTransferSrc
            : vk::ImageUsageFlagBits::eTransferDst;

        LocalImage result{};
        try {
            if (drmModifier != 0) {
                const vk::ImageDrmFormatModifierListCreateInfoEXT modifierList{
                    .drmFormatModifierCount = 1,
                    .pDrmFormatModifiers = &drmModifier
                };
                const vk::ExternalMemoryImageCreateInfo external{
                    .pNext = &modifierList,
                    .handleTypes = handleType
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
                result.image = device.createImageUnique(info, nullptr, dld);
            } else {
                const vk::ExternalMemoryImageCreateInfo external{
                    .handleTypes = handleType
                };
                const vk::ImageCreateInfo info{
                    .pNext = &external,
                    .imageType = vk::ImageType::e2D,
                    .format = format,
                    .extent = { extent.width, extent.height, 1 },
                    .mipLevels = 1,
                    .arrayLayers = layers,
                    .samples = vk::SampleCountFlagBits::e1,
                    .tiling = crossGpu
                        ? vk::ImageTiling::eLinear : vk::ImageTiling::eOptimal,
                    .usage = usage,
                    .sharingMode = vk::SharingMode::eExclusive,
                    .initialLayout = vk::ImageLayout::eUndefined
                };
                result.image = device.createImageUnique(info, nullptr, dld);
            }
        } catch (...) {
            ::close(fd);
            throw;
        }
        const auto requirements{device.getImageMemoryRequirements(
            *result.image, dld)};
        uint32_t typeBits = requirements.memoryTypeBits;
        if (crossGpu) {
            const auto properties = device.getMemoryFdPropertiesKHR(
                handleType, fd, dld);
            typeBits &= properties.memoryTypeBits;
            if (typeBits == 0) {
                ::close(fd);
                throw std::runtime_error(
                    "no compatible memory type for the imported DMA-BUF");
            }
        }
        result.memoryType = chooseMemoryType(
            physdev, dld, typeBits, result.deviceLocal);

        VkMemoryDedicatedAllocateInfo dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.image = static_cast<VkImage>(*result.image);

        VkImportMemoryFdInfoKHR import{};
        import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
        import.pNext = &dedicated;
        import.handleType = static_cast<VkExternalMemoryHandleTypeFlagBits>(
            handleType);
        import.fd = fd;

        const vk::MemoryAllocateInfo alloc{
            .pNext = &import,
            .allocationSize = requirements.size,
            .memoryTypeIndex = result.memoryType
        };
        try {
            result.memory = device.allocateMemoryUnique(alloc, nullptr, dld);
            device.bindImageMemory(*result.image, *result.memory, 0, dld);
        } catch (...) {
            // Vulkan owns fd after successful import; on failure close it.
            throw;
        }
        return result;
    }

    vk::UniqueSemaphore importTimeline(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::Device& device,
        int fd
    ) {
        const vk::SemaphoreTypeCreateInfo type{
            .semaphoreType = vk::SemaphoreType::eTimeline,
            .initialValue = 0
        };
        const vk::SemaphoreCreateInfo info{ .pNext = &type };
        auto semaphore = device.createSemaphoreUnique(info, nullptr, dld);
        const vk::ImportSemaphoreFdInfoKHR import{
            .semaphore = *semaphore,
            .handleType = vk::ExternalSemaphoreHandleTypeFlagBits::eOpaqueFd,
            .fd = fd
        };
        device.importSemaphoreFdKHR(import, dld);
        return semaphore;
    }

    void imageBarrier(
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

    void recordCopy(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::CommandBuffer& cmd,
        vk::Image src,
        vk::ImageLayout srcLayout,
        uint32_t srcLayer,
        vk::Image dst,
        vk::ImageLayout dstLayout,
        uint32_t dstLayer,
        vk::Extent2D extent,
        bool useCopy
    ) {
        imageBarrier(dld, cmd, src, srcLayout, vk::ImageLayout::eGeneral,
            {}, vk::AccessFlagBits::eTransferRead, srcLayer, 1);
        imageBarrier(dld, cmd, dst, dstLayout, vk::ImageLayout::eGeneral,
            {}, vk::AccessFlagBits::eTransferWrite, dstLayer, 1);

        if (useCopy) {
            const vk::ImageCopy region{
                .srcSubresource = {
                    vk::ImageAspectFlagBits::eColor, 0, srcLayer, 1
                },
                .srcOffset = { 0, 0, 0 },
                .dstSubresource = {
                    vk::ImageAspectFlagBits::eColor, 0, dstLayer, 1
                },
                .dstOffset = { 0, 0, 0 },
                .extent = { extent.width, extent.height, 1 }
            };
            cmd.copyImage(src, vk::ImageLayout::eGeneral,
                dst, vk::ImageLayout::eGeneral, { region }, dld);
        } else {
            const vk::ImageBlit blit{
                .srcSubresource = {
                    vk::ImageAspectFlagBits::eColor, 0, srcLayer, 1
                },
                .srcOffsets = {{
                    vk::Offset3D{ 0, 0, 0 },
                    vk::Offset3D{ static_cast<int32_t>(extent.width),
                      static_cast<int32_t>(extent.height), 1 }
                }},
                .dstSubresource = {
                    vk::ImageAspectFlagBits::eColor, 0, dstLayer, 1
                },
                .dstOffsets = {{
                    vk::Offset3D{ 0, 0, 0 },
                    vk::Offset3D{ static_cast<int32_t>(extent.width),
                      static_cast<int32_t>(extent.height), 1 }
                }}
            };
            cmd.blitImage(src, vk::ImageLayout::eGeneral,
                dst, vk::ImageLayout::eGeneral,
                { blit }, vk::Filter::eNearest, dld);
        }
    }

    std::pair<vk::UniqueBuffer, vk::UniqueDeviceMemory> uploadImage(
        const vk::detail::DispatchLoaderDynamic& dld,
        const vk::PhysicalDevice& physdev,
        const vk::Device& device,
        const vk::CommandBuffer& cmd,
        vk::Image image,
        uint32_t width,
        uint32_t height,
        uint32_t bytesPerPixel,
        const std::vector<uint8_t>& data
    ) {
        const size_t size = static_cast<size_t>(width) * height * bytesPerPixel;
        auto [buffer, memory] = vkutil::createBuffer(
            dld, device, physdev,
            vk::BufferUsageFlagBits::eTransferSrc,
            data.data(), size);
        const vk::BufferImageCopy region{
            .bufferOffset = 0,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = {
                vk::ImageAspectFlagBits::eColor, 0, 0, 1
            },
            .imageOffset = { 0, 0, 0 },
            .imageExtent = { width, height, 1 }
        };
        cmd.copyBufferToImage(*buffer, image,
            vk::ImageLayout::eGeneral, { region }, dld);
        return { std::move(buffer), std::move(memory) };
    }

    std::vector<uint8_t> makeTestFrame(
        uint32_t width,
        uint32_t height,
        bool hdr,
        uint32_t seed
    ) {
        const size_t pixels = static_cast<size_t>(width) * height;
        std::vector<uint8_t> data(pixels * (hdr ? 8 : 4));
        for (uint32_t y = 0; y < height; y++) {
            for (uint32_t x = 0; x < width; x++) {
                const size_t i = static_cast<size_t>(y) * width + x;
                const uint32_t r = (x * 3 + y + seed * 37) & 0xff;
                const uint32_t g = (x + y * 5 + seed * 19) & 0xff;
                const uint32_t b = ((x ^ y) + seed * 11) & 0xff;
                if (!hdr) {
                    data[i * 4 + 0] = static_cast<uint8_t>(r);
                    data[i * 4 + 1] = static_cast<uint8_t>(g);
                    data[i * 4 + 2] = static_cast<uint8_t>(b);
                    data[i * 4 + 3] = 255;
                } else {
                    // Store raw half-float values for the RGBA16F path.
                    auto half = [](float value) -> uint16_t {
                        uint32_t bits{};
                        std::memcpy(&bits, &value, sizeof(bits));
                        const uint32_t sign = (bits >> 16) & 0x8000u;
                        const int32_t exponent =
                            static_cast<int32_t>((bits >> 23) & 0xffu) - 127 + 15;
                        uint32_t mantissa = bits & 0x007fffffu;
                        if (exponent <= 0) {
                            if (exponent < -10)
                                return static_cast<uint16_t>(sign);
                            mantissa |= 0x00800000u;
                            return static_cast<uint16_t>(
                                sign | (mantissa >> (14 - exponent)));
                        }
                        if (exponent >= 31)
                            return static_cast<uint16_t>(sign | 0x7c00u);
                        return static_cast<uint16_t>(
                            sign | (static_cast<uint32_t>(exponent) << 10) |
                            (mantissa >> 13));
                    };
                    const uint16_t values[4] = {
                        half(static_cast<float>(r) / 255.0F),
                        half(static_cast<float>(g) / 255.0F),
                        half(static_cast<float>(b) / 255.0F),
                        half(1.0F)
                    };
                    std::memcpy(&data[i * 8], values, sizeof(values));
                }
            }
        }
        return data;
    }

    uint64_t selectLocalModifier(
        const vk::PhysicalDevice& physdev,
        const vk::detail::DispatchLoaderDynamic& dld,
        vk::Format format,
        uint64_t requested
    ) {
        if (requested != 0)
            return requested;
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
            "no single-plane DRM modifier for the requested format");
    }

    struct Stats {
        double mean{};
        double min{};
        double p50{};
        double p95{};
        double max{};
    };

    Stats stats(std::vector<double> values) {
        Stats out{};
        if (values.empty())
            return out;
        std::sort(values.begin(), values.end());
        out.min = values.front();
        out.max = values.back();
        out.mean = std::accumulate(values.begin(), values.end(), 0.0) /
            static_cast<double>(values.size());
        const auto percentile = [&](double fraction) {
            const size_t index = std::min(values.size() - 1,
                static_cast<size_t>(fraction * (values.size() - 1)));
            return values[index];
        };
        out.p50 = percentile(0.50);
        out.p95 = percentile(0.95);
        return out;
    }

    void printStats(const char* name, const Stats& s) {
        std::cout << "  " << name << ": mean " << std::fixed
                  << std::setprecision(3) << s.mean << " ms (min " << s.min
                  << ", p50 " << s.p50 << ", p95 " << s.p95
                  << ", max " << s.max << ")\n";
    }
}

int main(int argc, char** argv) {
    Options opts{};
    const std::array<option, 21> GETOPT{{
        { "local-gpu", required_argument, nullptr, 1 },
        { "gen-gpu", required_argument, nullptr, 2 },
        { "width", required_argument, nullptr, 'w' },
        { "height", required_argument, nullptr, 'h' },
        { "frames", required_argument, nullptr, 'n' },
        { "warmup", required_argument, nullptr, 3 },
        { "multiplier", required_argument, nullptr, 4 },
        { "generator", required_argument, nullptr, 5 },
        { "performance", no_argument, nullptr, 6 },
        { "video-safe", no_argument, nullptr, 7 },
        { "format", required_argument, nullptr, 8 },
        { "mode", required_argument, nullptr, 9 },
        { "copy", required_argument, nullptr, 10 },
        { "tiling", required_argument, nullptr, 11 },
        { "modifier", required_argument, nullptr, 12 },
        { "memory", required_argument, nullptr, 13 },
        { "force-cross", no_argument, nullptr, 14 },
        { "transport", required_argument, nullptr, 15 },
        { "out", required_argument, nullptr, 'o' },
        { nullptr, 0, nullptr, 0 }
    }};

    int c{};
    while ((c = getopt_long(argc, argv, "w:h:n:o:", GETOPT.data(), nullptr)) != -1) {
        switch (c) {
            case 1: opts.localGpu = optarg; break;
            case 2: opts.genGpu = optarg; break;
            case 'w': opts.width = static_cast<uint32_t>(std::stoul(optarg)); break;
            case 'h': opts.height = static_cast<uint32_t>(std::stoul(optarg)); break;
            case 'n': opts.frames = static_cast<uint32_t>(std::stoul(optarg)); break;
            case 3: opts.warmup = static_cast<uint32_t>(std::stoul(optarg)); break;
            case 4: opts.multiplier = static_cast<uint32_t>(std::stoul(optarg)); break;
            case 5: opts.generator = optarg; break;
            case 6: opts.performance = true; break;
            case 7: opts.videoSafe = true; break;
            case 8: opts.format = optarg; break;
            case 9: opts.mode = optarg; break;
            case 10: opts.copyMethod = optarg; break;
            case 11: opts.tiling = optarg; break;
            case 12:
                opts.tiling = "modifier";
                opts.modifier = std::strtoull(optarg, nullptr, 0);
                break;
            case 13: opts.memory = optarg; break;
            case 14: opts.forceCross = true; break;
            case 15: opts.transport = optarg; break;
            case 'o': opts.out = optarg; break;
            default:
                usage(argv[0]);
                return EXIT_FAILURE;
        }
    }
    if (opts.width == 0 || opts.height == 0 || opts.frames == 0 ||
        opts.multiplier < 2 || opts.multiplier > 4) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }
    const bool hdr = opts.format == "rgba16f" || opts.format == "rgba16";
    if (!hdr && opts.format != "rgba8") {
        std::cerr << "unknown --format: " << opts.format << "\n";
        return EXIT_FAILURE;
    }
    if (opts.mode != "full" && opts.mode != "transport") {
        std::cerr << "unknown --mode: " << opts.mode << "\n";
        return EXIT_FAILURE;
    }
    if (opts.copyMethod != "blit" && opts.copyMethod != "copy") {
        std::cerr << "unknown --copy: " << opts.copyMethod << "\n";
        return EXIT_FAILURE;
    }
    if (opts.tiling != "linear" && opts.tiling != "modifier") {
        std::cerr << "unknown --tiling: " << opts.tiling << "\n";
        return EXIT_FAILURE;
    }
    if (opts.memory != "device" && opts.memory != "system" &&
        opts.memory != "cached") {
        std::cerr << "unknown --memory: " << opts.memory << "\n";
        return EXIT_FAILURE;
    }
    if (opts.transport != "push" && opts.transport != "pull") {
        std::cerr << "unknown --transport: " << opts.transport << "\n";
        return EXIT_FAILURE;
    }

    try {
        vk::detail::DispatchLoaderDynamic dld{};
        auto instance{vkutil::createInstance(dld, "fg-cross-lab", vk::ApiVersion13)};
        const auto localPhysdev{vkutil::findPhysicalDevice(
            dld, *instance, opts.localGpu)};
        const auto genPhysdev{vkutil::findPhysicalDevice(
            dld, *instance, opts.genGpu.empty() ? "auto" : opts.genGpu)};
        const std::string localId{pciAddress(localPhysdev, dld, "local")};
        const std::string genId{pciAddress(genPhysdev, dld, "generator")};
        const vk::Format colorFormat{hdr
            ? vk::Format::eR16G16B16A16Sfloat
            : vk::Format::eR8G8B8A8Unorm};
        const bool sameGpu = localPhysdev == genPhysdev;
        const bool crossGpu = !sameGpu || opts.forceCross;
        const uint64_t drmModifier = (crossGpu && opts.tiling == "modifier")
            ? selectLocalModifier(localPhysdev, dld, colorFormat, opts.modifier)
            : 0;
        if (crossGpu && opts.tiling == "modifier") {
            char modifierText[32]{};
            std::snprintf(modifierText, sizeof(modifierText), "0x%llx",
                static_cast<unsigned long long>(drmModifier));
            setenv("OPENFG_CROSS_TILING", "modifier", 1);
            setenv("OPENFG_CROSS_MODIFIER", modifierText, 1);
        } else if (crossGpu) {
            setenv("OPENFG_CROSS_TILING", "linear", 1);
        }
        if (opts.memory != "device")
            setenv("OPENFG_CROSS_MEMORY", opts.memory.c_str(), 1);
        else
            unsetenv("OPENFG_CROSS_MEMORY");

        const uint32_t qfi{vkutil::findQueueFamilyIndex(
            dld, localPhysdev, vk::QueueFlagBits::eGraphics)};
        const float priority{1.0F};
        const vk::DeviceQueueCreateInfo queueInfo{
            .queueFamilyIndex = qfi,
            .queueCount = 1,
            .pQueuePriorities = &priority
        };
        const std::array<const char*, 5> deviceExtensions{
            vk::KHRExternalMemoryFdExtensionName,
            vk::KHRExternalSemaphoreFdExtensionName,
            vk::EXTExternalMemoryDmaBufExtensionName,
            vk::KHRExternalMemoryExtensionName,
            vk::EXTImageDrmFormatModifierExtensionName
        };
        const vk::PhysicalDeviceVulkan12Features vk12{
            .timelineSemaphore = vk::True
        };
        const vk::DeviceCreateInfo deviceInfo{
            .pNext = &vk12,
            .queueCreateInfoCount = 1,
            .pQueueCreateInfos = &queueInfo,
            .enabledExtensionCount = static_cast<uint32_t>(
                deviceExtensions.size()),
            .ppEnabledExtensionNames = deviceExtensions.data()
        };
        auto device{localPhysdev.createDeviceUnique(deviceInfo, nullptr, dld)};
        dld.init(*device);
        const vk::Queue queue{device->getQueue(qfi, 0, dld)};

        const vk::Extent2D extent{opts.width, opts.height};
        const uint32_t bytesPerPixel{hdr ? 8u : 4u};

        openfg::Generator generator{openfg::Generator::Flow};
        if (opts.generator == "blend")
            generator = openfg::Generator::Blend;
        else if (opts.generator == "hold")
            generator = openfg::Generator::Hold;
        else if (opts.generator == "ffx")
            generator = openfg::Generator::Ffx;
        else if (opts.generator != "flow")
            throw std::runtime_error("unknown generator: " + opts.generator);

        const bool pullTransport = opts.transport == "pull";
        if (pullTransport && (!crossGpu || opts.mode != "full"))
            throw std::runtime_error(
                "pull transport requires two GPUs and --mode full");
        if (pullTransport && opts.tiling != "linear")
            throw std::runtime_error(
                "pull transport currently requires linear shared images");
        if (pullTransport && opts.memory != "device")
            throw std::runtime_error(
                "pull transport requires device-local shared images");

        ExportedImage exportedSource;
        ExportedImage exportedDest;
        openfg::PullFds pullFds{};
        if (pullTransport) {
            exportedSource = createExportableImage(
                dld, localPhysdev, *device, extent, colorFormat, 2,
                vk::ImageUsageFlagBits::eTransferDst);
            exportedDest = createExportableImage(
                dld, localPhysdev, *device, extent, colorFormat,
                openfg::kMaxInterpolatedFrames,
                vk::ImageUsageFlagBits::eTransferSrc);
            pullFds.sourceFd = exportedSource.fd;
            pullFds.destinationFd = exportedDest.fd;
        }

        openfg::Instance backend(
            genId, std::filesystem::path{}, crossGpu, true, nullptr);
        openfg::Context context(
            backend, opts.width, opts.height,
            opts.performance, opts.videoSafe,
            colorFormat, generator, openfg::HdrTransfer{}, pullFds);
        const auto fds = context.exportFds();

        LocalImage sharedSource;
        LocalImage sharedDest;
        if (pullTransport) {
            if (fds.sourceFd >= 0 || fds.destinationFd >= 0)
                throw std::runtime_error(
                    "backend returned image descriptors in pull mode");
            sharedSource = std::move(exportedSource.local);
            sharedDest = std::move(exportedDest.local);
        } else {
            sharedSource = importImage(
                dld, localPhysdev, *device, extent, colorFormat, 2,
                false, crossGpu, drmModifier, fds.sourceFd);
            sharedDest = importImage(
                dld, localPhysdev, *device, extent, colorFormat,
                openfg::kMaxInterpolatedFrames, true, crossGpu, drmModifier,
                fds.destinationFd);
        }
        auto timeline = importTimeline(dld, *device, fds.syncFd);

        const vk::ImageUsageFlags localUsage{
            vk::ImageUsageFlagBits::eTransferSrc |
            vk::ImageUsageFlagBits::eTransferDst
        };
        LocalImage localA = createLocalImage(
            dld, localPhysdev, *device, extent, colorFormat, localUsage);
        LocalImage localB = createLocalImage(
            dld, localPhysdev, *device, extent, colorFormat, localUsage);
        LocalImage localDest = createLocalImage(
            dld, localPhysdev, *device, extent, colorFormat, localUsage);

        auto pool{vkutil::createCommandPool(dld, *device, qfi, true)};
        auto fence{vkutil::createFence(dld, *device)};

        const uint32_t generatedPerFrame = opts.multiplier - 1;
        const uint32_t totalFrames = opts.warmup + opts.frames;
        const uint32_t copiesPerFrame = 1 + generatedPerFrame;
        const uint32_t queryCount = totalFrames * copiesPerFrame * 2;
        auto queryPool{device->createQueryPoolUnique({
            .queryType = vk::QueryType::eTimestamp,
            .queryCount = queryCount
        }, nullptr, dld)};
        device->resetQueryPool(*queryPool, 0, queryCount, dld);

        // Upload two synthetic frames to the local source images and
        // initialize every imported/local image to GENERAL.
        {
            auto setup{vkutil::createCommandBuffer(dld, *device, *pool)};
            setup->begin({ .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
                dld);
            for (auto [image, layers] : std::array{
                    std::pair{*localA.image, 1u},
                    std::pair{*localB.image, 1u},
                    std::pair{*localDest.image, 1u},
                    std::pair{*sharedSource.image, 2u},
                    std::pair{*sharedDest.image,
                        openfg::kMaxInterpolatedFrames}}) {
                imageBarrier(dld, *setup, image,
                    vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
                    {}, {}, 0, layers);
            }
            const auto frameA = makeTestFrame(opts.width, opts.height, hdr, 0);
            const auto frameB = makeTestFrame(opts.width, opts.height, hdr, 1);
            std::vector<std::pair<vk::UniqueBuffer, vk::UniqueDeviceMemory>>
                uploads;
            uploads.push_back(uploadImage(dld, localPhysdev, *device, *setup,
                *localA.image, opts.width, opts.height, bytesPerPixel, frameA));
            uploads.push_back(uploadImage(dld, localPhysdev, *device, *setup,
                *localB.image, opts.width, opts.height, bytesPerPixel, frameB));
            setup->end(dld);
            queue.submit({{
                .commandBufferCount = 1,
                .pCommandBuffers = &*setup,
            }}, *fence, dld);
            if (device->waitForFences(*fence, true, UINT64_MAX, dld) !=
                vk::Result::eSuccess)
                throw std::runtime_error("setup fence failed");
            device->resetFences(*fence, dld);
        }

        const bool useCopy = opts.copyMethod == "copy";
        uint64_t syncValue{0};
        uint64_t iteration{0};
        std::vector<std::unique_ptr<vk::UniqueCommandBuffer>> commands;
        commands.reserve(static_cast<size_t>(opts.frames) * copiesPerFrame);

        const auto submitFrame = [&](uint32_t frame, bool lastOverall) {
            const uint32_t queryBase = frame * copiesPerFrame * 2;
            auto sourceCommand{vkutil::createCommandBuffer(dld, *device, *pool)};
            sourceCommand->begin(
                { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit }, dld);
            sourceCommand->writeTimestamp(vk::PipelineStageFlagBits::eTransfer,
                *queryPool, queryBase, dld);
            const vk::Image localSource = (iteration % 2) == 0
                ? *localA.image : *localB.image;
            recordCopy(dld, *sourceCommand, localSource,
                vk::ImageLayout::eGeneral, 0,
                *sharedSource.image, vk::ImageLayout::eGeneral,
                static_cast<uint32_t>(iteration % 2),
                extent, useCopy);
            sourceCommand->writeTimestamp(vk::PipelineStageFlagBits::eTransfer,
                *queryPool, queryBase + 1, dld);
            sourceCommand->end(dld);

            if (opts.mode == "full") {
                const uint64_t sourceSync = syncValue + 1;
                const vk::TimelineSemaphoreSubmitInfo sourceTimeline{
                    .signalSemaphoreValueCount = 1,
                    .pSignalSemaphoreValues = &sourceSync
                };
                const vk::SubmitInfo sourceSubmit{
                    .pNext = &sourceTimeline,
                    .commandBufferCount = 1,
                    .pCommandBuffers = &*sourceCommand,
                    .signalSemaphoreCount = 1,
                    .pSignalSemaphores = &*timeline
                };
                queue.submit({ sourceSubmit }, VK_NULL_HANDLE, dld);

                context.dispatch(generatedPerFrame);
                uint64_t generatedSync = sourceSync;
                for (uint32_t i = 0; i < generatedPerFrame; i++) {
                    context.acquire();
                    generatedSync++;
                    const uint32_t q = queryBase + 2 + i * 2;
                    auto destCommand{vkutil::createCommandBuffer(
                        dld, *device, *pool)};
                    destCommand->begin(
                        { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
                        dld);
                    destCommand->writeTimestamp(
                        vk::PipelineStageFlagBits::eTransfer,
                        *queryPool, q, dld);
                    recordCopy(dld, *destCommand,
                        *sharedDest.image, vk::ImageLayout::eGeneral, i,
                        *localDest.image, vk::ImageLayout::eGeneral, 0,
                        extent, useCopy);
                    destCommand->writeTimestamp(
                        vk::PipelineStageFlagBits::eTransfer,
                        *queryPool, q + 1, dld);
                    destCommand->end(dld);

                    const vk::TimelineSemaphoreSubmitInfo destTimeline{
                        .waitSemaphoreValueCount = 1,
                        .pWaitSemaphoreValues = &generatedSync
                    };
                    const vk::PipelineStageFlags waitStage{
                        vk::PipelineStageFlagBits::eAllCommands
                    };
                    const bool submitFence =
                        lastOverall && i + 1 == generatedPerFrame;
                    const vk::SubmitInfo destSubmit{
                        .pNext = &destTimeline,
                        .waitSemaphoreCount = 1,
                        .pWaitSemaphores = &*timeline,
                        .pWaitDstStageMask = &waitStage,
                        .commandBufferCount = 1,
                        .pCommandBuffers = &*destCommand
                    };
                    queue.submit({ destSubmit },
                        submitFence ? *fence : VK_NULL_HANDLE, dld);
                    commands.push_back(
                        std::make_unique<vk::UniqueCommandBuffer>(
                            std::move(destCommand)));
                }
                syncValue = generatedSync;
            } else {
                const vk::SubmitInfo sourceSubmit{
                    .commandBufferCount = 1,
                    .pCommandBuffers = &*sourceCommand
                };
                queue.submit({ sourceSubmit }, VK_NULL_HANDLE, dld);
                for (uint32_t i = 0; i < generatedPerFrame; i++) {
                    const uint32_t q = queryBase + 2 + i * 2;
                    auto destCommand{vkutil::createCommandBuffer(
                        dld, *device, *pool)};
                    destCommand->begin(
                        { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
                        dld);
                    destCommand->writeTimestamp(
                        vk::PipelineStageFlagBits::eTransfer,
                        *queryPool, q, dld);
                    recordCopy(dld, *destCommand,
                        *sharedDest.image, vk::ImageLayout::eGeneral, i,
                        *localDest.image, vk::ImageLayout::eGeneral, 0,
                        extent, useCopy);
                    destCommand->writeTimestamp(
                        vk::PipelineStageFlagBits::eTransfer,
                        *queryPool, q + 1, dld);
                    destCommand->end(dld);
                    const bool submitFence =
                        lastOverall && i + 1 == generatedPerFrame;
                    const vk::SubmitInfo destSubmit{
                        .commandBufferCount = 1,
                        .pCommandBuffers = &*destCommand
                    };
                    queue.submit({ destSubmit },
                        submitFence ? *fence : VK_NULL_HANDLE, dld);
                    commands.push_back(
                        std::make_unique<vk::UniqueCommandBuffer>(
                            std::move(destCommand)));
                }
            }
            commands.push_back(
                std::make_unique<vk::UniqueCommandBuffer>(
                    std::move(sourceCommand)));
            iteration++;
        };

        for (uint32_t frame = 0; frame < opts.warmup; frame++)
            submitFrame(frame, frame + 1 == opts.warmup);
        if (opts.warmup > 0) {
            if (device->waitForFences(*fence, true, UINT64_MAX, dld) !=
                vk::Result::eSuccess)
                throw std::runtime_error("warmup fence failed");
            device->resetFences(*fence, dld);
            // Release warmup command buffers. Command buffers from the
            // resettable pool can be freed individually after completion.
            commands.clear();
        }

        const auto begin = std::chrono::steady_clock::now();
        for (uint32_t frame = opts.warmup; frame < totalFrames; frame++)
            submitFrame(frame, frame + 1 == totalFrames);
        if (device->waitForFences(*fence, true, UINT64_MAX, dld) !=
            vk::Result::eSuccess)
            throw std::runtime_error("final fence failed");
        const auto end = std::chrono::steady_clock::now();
        device->waitIdle(dld);
        context.idle();

        std::vector<uint64_t> timestamps(queryCount);
        const auto queryResult{device->getQueryPoolResults(
            *queryPool,
            0, queryCount,
            timestamps.size() * sizeof(uint64_t),
            timestamps.data(),
            sizeof(uint64_t),
            vk::QueryResultFlagBits::e64,
            dld)};
        if (queryResult != vk::Result::eSuccess)
            throw std::runtime_error("query readback failed");

        const auto props{localPhysdev.getProperties(dld)};
        const double period{static_cast<double>(props.limits.timestampPeriod)};

        std::vector<double> sourceTimes;
        std::vector<double> destTimes;
        std::vector<double> firstDestStartAfterSource;
        sourceTimes.reserve(opts.frames);
        destTimes.reserve(opts.frames * generatedPerFrame);
        for (uint32_t frame = opts.warmup; frame < totalFrames; frame++) {
            const uint32_t base = frame * copiesPerFrame * 2;
            const double sourceMs = static_cast<double>(
                timestamps.at(base + 1) - timestamps.at(base)) * period / 1e6;
            sourceTimes.push_back(sourceMs);
            for (uint32_t i = 0; i < generatedPerFrame; i++) {
                const uint32_t q = base + 2 + i * 2;
                const double destMs = static_cast<double>(
                    timestamps.at(q + 1) - timestamps.at(q)) * period / 1e6;
                destTimes.push_back(destMs);
                if (i == 0) {
                    const double gap = static_cast<double>(
                        timestamps.at(q) - timestamps.at(base + 1)) *
                        period / 1e6;
                    firstDestStartAfterSource.push_back(gap);
                }
            }
        }

        std::cout << "local GPU   : " << localId << " ("
                  << props.deviceName.data() << ")\n"
                  << "gen GPU     : " << genId << " ["
                  << (sameGpu ? "same" : "cross") << "]\n"
                  << "extent      : " << opts.width << "x" << opts.height
                  << " " << opts.format << "\n"
                  << "mode        : " << opts.mode << ", copy="
                  << opts.copyMethod << ", tiling=" << opts.tiling;
        if (drmModifier != 0) {
            std::cout << " (0x" << std::hex << drmModifier << std::dec << ")";
        }
        std::cout << ", memory=" << opts.memory
                  << ", transport=" << opts.transport
                  << ", multiplier=" << opts.multiplier
                  << ", generator=" << opts.generator
                  << (opts.performance ? " (performance)" : "") << "\n"
                  << "frames      : " << opts.frames
                  << " (+" << opts.warmup << " warmup)\n";

        const double frameWallMs = std::chrono::duration<double, std::milli>(
            end - begin).count() / static_cast<double>(opts.frames);
        std::cout << "wall avg    : " << std::fixed << std::setprecision(3)
                  << frameWallMs << " ms per real frame\n";
        printStats("source copy", stats(sourceTimes));
        printStats("dest copy  ", stats(destTimes));
        printStats("sync gap   ", stats(firstDestStartAfterSource));
        std::cout << "import mem  : src type " << sharedSource.memoryType
                  << (sharedSource.deviceLocal ? " (device-local)" : " (host/system)")
                  << ", dst type " << sharedDest.memoryType
                  << (sharedDest.deviceLocal ? " (device-local)" : " (host/system)")
                  << "\n";

        if (!opts.out.empty()) {
            if (hdr) {
                std::cerr << "--out currently supports rgba8 only\n";
            } else {
                const size_t size = static_cast<size_t>(opts.width) *
                    opts.height * 4;
                auto [buffer, memory] = vkutil::createBuffer(
                    dld, *device, localPhysdev,
                    vk::BufferUsageFlagBits::eTransferDst,
                    nullptr, size);
                auto cmd{vkutil::createCommandBuffer(dld, *device, *pool)};
                cmd->begin(
                    { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
                    dld);
                const vk::BufferImageCopy region{
                    .bufferOffset = 0,
                    .bufferRowLength = 0,
                    .bufferImageHeight = 0,
                    .imageSubresource = {
                        vk::ImageAspectFlagBits::eColor, 0, 0, 1
                    },
                    .imageOffset = { 0, 0, 0 },
                    .imageExtent = { opts.width, opts.height, 1 }
                };
                cmd->copyImageToBuffer(*localDest.image,
                    vk::ImageLayout::eGeneral, *buffer, { region }, dld);
                cmd->end(dld);
                device->resetFences(*fence, dld);
                queue.submit({{
                    .commandBufferCount = 1,
                    .pCommandBuffers = &*cmd
                }}, *fence, dld);
                if (device->waitForFences(*fence, true, UINT64_MAX, dld) !=
                    vk::Result::eSuccess)
                    throw std::runtime_error("output fence failed");
                std::vector<uint8_t> bytes(size);
                void* mapped{device->mapMemory(*memory, 0, size, {}, dld)};
                std::memcpy(bytes.data(), mapped, size);
                device->unmapMemory(*memory, dld);
                std::ofstream file(opts.out, std::ios::binary | std::ios::trunc);
                if (!file)
                    throw std::runtime_error("cannot open output " + opts.out.string());
                file.write(reinterpret_cast<const char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "fg-cross-lab: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
