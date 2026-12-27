/* SPDX-License-Identifier: MIT */

#include "scaler/gate/gate_features.hpp"

#include "openfg_shaders.hpp"
#include "vkutil/vkutil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace openfg::scaler {
namespace {

constexpr uint32_t kFeatureCount = 31;

struct Buffer {
    vk::UniqueBuffer buffer;
    vk::UniqueDeviceMemory memory;
    vk::DeviceSize size{};
};

struct Image {
    vk::UniqueImage image;
    vk::UniqueDeviceMemory memory;
    vk::UniqueImageView view;
    vk::Extent2D extent{};
    vk::Format format{vk::Format::eUndefined};
};

struct Pass {
    vk::UniqueDescriptorSetLayout setLayout;
    vk::UniquePipelineLayout pipelineLayout;
    vk::UniquePipeline pipeline;
    vk::DescriptorSet set;
    vk::ShaderStageFlags stage{vk::ShaderStageFlagBits::eCompute};
    uint32_t pushSize{};
};

struct DimsPush {
    uint32_t width;
    uint32_t height;
    uint32_t swap;
    uint32_t pad;
};

struct BlurPush {
    uint32_t width;
    uint32_t height;
    uint32_t radius;
    uint32_t pad;
    float weights[15];
};

struct TilePush {
    uint32_t width;
    uint32_t height;
    uint32_t tile;
    uint32_t pad;
};

struct BicubicPush {
    uint32_t lowWidth;
    uint32_t lowHeight;
    uint32_t highWidth;
    uint32_t highHeight;
};

struct Gaussian {
    uint32_t radius{};
    float weights[15]{};
};

Gaussian gaussianWeights(float sigma)
{
    Gaussian result;
    result.radius = static_cast<uint32_t>(
        std::ceil(4.0F * sigma + 0.5F));
    const int radius = static_cast<int>(result.radius);
    std::array<float, 15> values{};
    float sum = 0.0F;
    for (int i = -radius; i <= radius; ++i) {
        const float value = std::exp(
            -static_cast<float>(i * i) / (2.0F * sigma * sigma));
        values[static_cast<size_t>(i + radius)] = value;
        sum += value;
    }
    for (int i = 0; i <= radius * 2; ++i)
        result.weights[i] = values[static_cast<size_t>(i)] / sum;
    return result;
}

vk::DescriptorSetLayoutBinding storageBinding(uint32_t binding)
{
    return {
        .binding = binding,
        .descriptorType = vk::DescriptorType::eStorageBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eCompute
    };
}

vk::DescriptorSetLayoutBinding sampledBinding(uint32_t binding)
{
    return {
        .binding = binding,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eCompute
    };
}

Buffer createBuffer(
    Runtime& runtime,
    vk::DeviceSize size,
    vk::BufferUsageFlags usage,
    bool hostVisible,
    const void* data = nullptr
) {
    const vk::BufferCreateInfo info{
        .size = size,
        .usage = usage,
        .sharingMode = vk::SharingMode::eExclusive
    };
    Buffer result;
    result.buffer = runtime.device->createBufferUnique(
        info, nullptr, runtime.dld);
    const auto requirements =
        runtime.device->getBufferMemoryRequirements(
            *result.buffer, runtime.dld);
    result.memory = vkutil::allocateMemory(
        runtime.dld, *runtime.device, runtime.physical,
        requirements.size, requirements.memoryTypeBits, hostVisible);
    runtime.device->bindBufferMemory(
        *result.buffer, *result.memory, 0, runtime.dld);
    result.size = size;
    if (data) {
        void* mapped{};
        if (runtime.device->mapMemory(
                *result.memory, 0, size, {}, &mapped,
                runtime.dld) != vk::Result::eSuccess)
            throw std::runtime_error("cannot map gate buffer");
        std::memcpy(mapped, data, static_cast<size_t>(size));
        runtime.device->unmapMemory(*result.memory, runtime.dld);
    }
    return result;
}

Image createImage(
    Runtime& runtime,
    vk::Extent2D extent,
    vk::Format format,
    vk::ImageUsageFlags usage
) {
    Image result;
    result.extent = extent;
    result.format = format;
    result.image = vkutil::createImage(
        runtime.dld, *runtime.device, extent, format, 1, usage);
    const auto requirements =
        runtime.device->getImageMemoryRequirements(
            *result.image, runtime.dld);
    result.memory = vkutil::allocateMemory(
        runtime.dld, *runtime.device, runtime.physical,
        requirements.size, requirements.memoryTypeBits, false);
    runtime.device->bindImageMemory(
        *result.image, *result.memory, 0, runtime.dld);
    result.view = vkutil::createImageView(
        runtime.dld, *runtime.device, *result.image, format, 1);
    return result;
}

Pass makePass(
    Runtime& runtime,
    vk::DescriptorPool pool,
    const char* shader,
    std::vector<vk::DescriptorSetLayoutBinding> bindings,
    uint32_t pushSize
) {
    auto [setLayout, pipelineLayout] = vkutil::createLayout(
        runtime.dld, *runtime.device, bindings, pushSize);
    const auto code = openfg::embeddedShader(shader);
    if (code.empty())
        throw std::runtime_error(
            "missing embedded shader " + std::string(shader));
    auto module = vkutil::createShaderModule(
        runtime.dld, *runtime.device, code);
    const vk::ComputePipelineCreateInfo info{
        .stage = {
            .stage = vk::ShaderStageFlagBits::eCompute,
            .module = *module,
            .pName = "main"
        },
        .layout = *pipelineLayout
    };
    auto result = runtime.device->createComputePipelineUnique(
        nullptr, info, nullptr, runtime.dld);
    if (result.result != vk::Result::eSuccess)
        throw std::runtime_error(
            "pipeline creation failed for " + std::string(shader));
    const vk::DescriptorSet set = runtime.device->allocateDescriptorSets({
        .descriptorPool = pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &*setLayout
    }, runtime.dld).front();
    return {
        std::move(setLayout),
        std::move(pipelineLayout),
        std::move(result.value),
        set,
        vk::ShaderStageFlagBits::eCompute,
        pushSize
    };
}

void writeBuffers(
    Runtime& runtime,
    vk::DescriptorSet set,
    const std::vector<std::pair<uint32_t, vk::Buffer>>& bindings
) {
    std::vector<vk::DescriptorBufferInfo> infos;
    std::vector<vk::WriteDescriptorSet> writes;
    infos.reserve(bindings.size());
    writes.reserve(bindings.size());
    for (const auto& [binding, buffer] : bindings) {
        infos.push_back({
            .buffer = buffer,
            .offset = 0,
            .range = VK_WHOLE_SIZE
        });
        writes.push_back({
            .dstSet = set,
            .dstBinding = binding,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = &infos.back()
        });
    }
    runtime.device->updateDescriptorSets(
        static_cast<uint32_t>(writes.size()), writes.data(),
        0, nullptr, runtime.dld);
}

void writeImage(
    Runtime& runtime,
    vk::DescriptorSet set,
    uint32_t binding,
    vk::Sampler sampler,
    vk::ImageView view
) {
    const vk::DescriptorImageInfo info{
        .sampler = sampler,
        .imageView = view,
        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal
    };
    const vk::WriteDescriptorSet write{
        .dstSet = set,
        .dstBinding = binding,
        .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .pImageInfo = &info
    };
    runtime.device->updateDescriptorSets(
        1, &write, 0, nullptr, runtime.dld);
}

void bufferBarrier(vk::CommandBuffer command, Runtime& runtime)
{
    const vk::MemoryBarrier barrier{
        .srcAccessMask = vk::AccessFlagBits::eShaderWrite,
        .dstAccessMask = vk::AccessFlagBits::eShaderRead |
            vk::AccessFlagBits::eShaderWrite
    };
    command.pipelineBarrier(
        vk::PipelineStageFlagBits::eComputeShader,
        vk::PipelineStageFlagBits::eComputeShader,
        {}, { barrier }, {}, {}, runtime.dld);
}

void hostBarrier(vk::CommandBuffer command, Runtime& runtime)
{
    const vk::MemoryBarrier barrier{
        .srcAccessMask = vk::AccessFlagBits::eShaderWrite,
        .dstAccessMask = vk::AccessFlagBits::eHostRead
    };
    command.pipelineBarrier(
        vk::PipelineStageFlagBits::eComputeShader,
        vk::PipelineStageFlagBits::eHost,
        {}, { barrier }, {}, {}, runtime.dld);
}

void imageBarrier(
    Runtime& runtime,
    vk::CommandBuffer command,
    vk::Image image,
    vk::ImageLayout oldLayout,
    vk::ImageLayout newLayout,
    vk::AccessFlags srcAccess,
    vk::AccessFlags dstAccess,
    vk::PipelineStageFlags srcStage,
    vk::PipelineStageFlags dstStage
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
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .levelCount = 1,
            .layerCount = 1
        }
    };
    command.pipelineBarrier(
        srcStage, dstStage, {}, {}, {}, { barrier }, runtime.dld);
}

} // namespace

struct GateFeaturePass::Impl {
    Runtime& runtime;
    uint32_t lowWidth{};
    uint32_t lowHeight{};
    uint32_t tile{};
    uint32_t tilesX{};
    uint32_t tilesY{};
    std::vector<GateTile> tiles;

    vk::UniqueSampler sampler;
    vk::UniqueDescriptorPool pool;

    Pass fuseLow;
    Pass fuseHigh;
    Pass bicubic;
    Pass diffGrad;
    Pass reduceStats;
    Pass reducePct;

    Buffer lowLuma;
    Buffer lowHf;
    Buffer lowLocalVariance;
    Buffer lowGx;
    Buffer lowGy;
    Buffer lowGrad;
    Buffer lowLap;
    Buffer lowColor;
    Buffer lowSat;
    Buffer easuLuma;
    Buffer easuHf;
    Buffer easuGrad;
    Buffer easuLap;
    Buffer diff;
    Buffer diffGradBuffer;
    Buffer featureBuffer;

    Image lowImage;
    Image easuImage;
    bool uploaded{};
    bool resourcesReady{};

    Impl(Runtime& runtime_, uint32_t width, uint32_t height, uint32_t tile_)
        : runtime{runtime_}
    {
        setGeometry(width, height, tile_);
        sampler = vkutil::createSampler(
            runtime.dld, *runtime.device,
            vk::SamplerAddressMode::eClampToEdge,
            vk::CompareOp::eNever, false);
        const std::array<vk::DescriptorPoolSize, 2> sizes{{
            {
                .type = vk::DescriptorType::eStorageBuffer,
                .descriptorCount = 64
            },
            {
                .type = vk::DescriptorType::eCombinedImageSampler,
                .descriptorCount = 4
            }
        }};
        pool = runtime.device->createDescriptorPoolUnique({
            .maxSets = 16,
            .poolSizeCount = static_cast<uint32_t>(sizes.size()),
            .pPoolSizes = sizes.data()
        }, nullptr, runtime.dld);
        createPasses();
        createResources();
    }

    ~Impl()
    {
        if (runtime.device)
            runtime.device->waitIdle(runtime.dld);
    }

    void setGeometry(uint32_t width, uint32_t height, uint32_t tile_)
    {
        if (width == 0 || height == 0 || tile_ == 0)
            throw std::runtime_error(
                "gate feature pass needs non-zero extents and tile");
        lowWidth = width;
        lowHeight = height;
        tile = tile_;
        tilesX = (lowWidth + tile - 1) / tile;
        tilesY = (lowHeight + tile - 1) / tile;
        tiles.clear();
        tiles.reserve(static_cast<size_t>(tilesX) * tilesY);
        for (uint32_t ty = 0; ty < tilesY; ++ty) {
            for (uint32_t tx = 0; tx < tilesX; ++tx) {
                tiles.push_back({
                    tx * tile,
                    ty * tile,
                    std::min(tile, lowWidth - tx * tile),
                    std::min(tile, lowHeight - ty * tile)
                });
            }
        }
    }

    void createPasses()
    {
        fuseLow = makePass(runtime, *pool, "gate_fuse_low",
            { sampledBinding(0), storageBinding(1), storageBinding(2),
                storageBinding(3), storageBinding(4), storageBinding(5),
                storageBinding(6), storageBinding(7), storageBinding(8),
                storageBinding(9) },
            sizeof(BlurPush));
        fuseHigh = makePass(runtime, *pool, "gate_fuse_high",
            { sampledBinding(0), storageBinding(1), storageBinding(2),
                storageBinding(3), storageBinding(4) },
            sizeof(BlurPush));
        bicubic = makePass(runtime, *pool, "gate_bicubic_diff",
            { storageBinding(0), storageBinding(1), storageBinding(2) },
            sizeof(BicubicPush));
        diffGrad = makePass(runtime, *pool, "gate_diff_grad",
            { storageBinding(0), storageBinding(1) }, sizeof(DimsPush));
        reduceStats = makePass(runtime, *pool, "gate_reduce_stats",
            { storageBinding(0), storageBinding(1), storageBinding(2),
                storageBinding(3), storageBinding(4), storageBinding(5),
                storageBinding(6), storageBinding(7), storageBinding(8),
                storageBinding(9), storageBinding(10), storageBinding(11),
                storageBinding(12), storageBinding(13), storageBinding(14),
                storageBinding(15) },
            sizeof(TilePush));
        reducePct = makePass(runtime, *pool, "gate_reduce_pct",
            { storageBinding(0), storageBinding(1), storageBinding(2),
                storageBinding(3), storageBinding(4), storageBinding(5),
                storageBinding(6) },
            sizeof(TilePush));
    }

    void destroyBuffers()
    {
        resourcesReady = false;
        lowLuma = {};
        lowHf = {};
        lowLocalVariance = {};
        lowGx = {};
        lowGy = {};
        lowGrad = {};
        lowLap = {};
        lowColor = {};
        lowSat = {};
        easuLuma = {};
        easuHf = {};
        easuGrad = {};
        easuLap = {};
        diff = {};
        diffGradBuffer = {};
        featureBuffer = {};
    }

    void destroyUploadedImages()
    {
        uploaded = false;
        lowImage = {};
        easuImage = {};
    }

    void createResources()
    {
        const auto lowPixels =
            static_cast<size_t>(lowWidth) * lowHeight;
        const auto highPixels =
            static_cast<size_t>(lowWidth) * lowHeight * 4;
        const vk::DeviceSize lowBytes =
            static_cast<vk::DeviceSize>(lowPixels * sizeof(float));
        const vk::DeviceSize highBytes =
            static_cast<vk::DeviceSize>(highPixels * sizeof(float));
        const auto storage = vk::BufferUsageFlagBits::eStorageBuffer |
            vk::BufferUsageFlagBits::eTransferSrc |
            vk::BufferUsageFlagBits::eTransferDst;
        const auto deviceStorage = vk::BufferUsageFlagBits::eStorageBuffer;
        (void)storage;

        lowLuma = createBuffer(runtime, lowBytes, deviceStorage, false);
        lowHf = createBuffer(runtime, lowBytes, deviceStorage, false);
        lowLocalVariance = createBuffer(runtime, lowBytes, deviceStorage, false);
        lowGx = createBuffer(runtime, lowBytes, deviceStorage, false);
        lowGy = createBuffer(runtime, lowBytes, deviceStorage, false);
        lowGrad = createBuffer(runtime, lowBytes, deviceStorage, false);
        lowLap = createBuffer(runtime, lowBytes, deviceStorage, false);
        lowColor = createBuffer(runtime, lowBytes, deviceStorage, false);
        lowSat = createBuffer(runtime, lowBytes, deviceStorage, false);
        easuLuma = createBuffer(runtime, highBytes, deviceStorage, false);
        easuHf = createBuffer(runtime, highBytes, deviceStorage, false);
        easuGrad = createBuffer(runtime, highBytes, deviceStorage, false);
        easuLap = createBuffer(runtime, highBytes, deviceStorage, false);
        diff = createBuffer(runtime, highBytes, deviceStorage, false);
        diffGradBuffer = createBuffer(runtime, highBytes, deviceStorage, false);
        featureBuffer = createBuffer(
            runtime,
            static_cast<vk::DeviceSize>(
                tiles.size() * kFeatureCount * sizeof(float)),
            vk::BufferUsageFlagBits::eStorageBuffer, true);

        const auto h = [](const Buffer& buffer) { return *buffer.buffer; };
        writeBuffers(runtime, fuseLow.set,
            { { 1, h(lowLuma) }, { 2, h(lowHf) },
              { 3, h(lowLocalVariance) }, { 4, h(lowGx) },
              { 5, h(lowGy) }, { 6, h(lowGrad) }, { 7, h(lowLap) },
              { 8, h(lowColor) }, { 9, h(lowSat) } });
        writeBuffers(runtime, fuseHigh.set,
            { { 1, h(easuLuma) }, { 2, h(easuHf) }, { 3, h(easuGrad) },
              { 4, h(easuLap) } });
        writeBuffers(runtime, bicubic.set,
            { { 0, h(lowLuma) }, { 1, h(easuLuma) }, { 2, h(diff) } });
        writeBuffers(runtime, diffGrad.set,
            { { 0, h(diff) }, { 1, h(diffGradBuffer) } });
        writeBuffers(runtime, reduceStats.set,
            { { 0, h(lowLuma) }, { 1, h(lowGrad) }, { 2, h(lowGx) },
              { 3, h(lowGy) }, { 4, h(lowLap) }, { 5, h(lowHf) },
              { 6, h(lowLocalVariance) }, { 7, h(lowColor) },
              { 8, h(lowSat) }, { 9, h(easuLuma) }, { 10, h(easuGrad) },
              { 11, h(easuLap) }, { 12, h(easuHf) }, { 13, h(diff) },
              { 14, h(diffGradBuffer) }, { 15, h(featureBuffer) } });
        writeBuffers(runtime, reducePct.set,
            { { 0, h(lowLuma) }, { 1, h(lowGrad) }, { 2, h(lowHf) },
              { 3, h(easuGrad) }, { 4, h(easuHf) }, { 5, h(diff) },
              { 6, h(featureBuffer) } });
        resourcesReady = true;
    }

    void updateInputs(vk::ImageView low, vk::ImageView easu)
    {
        writeImage(runtime, fuseLow.set, 0, *sampler, low);
        writeImage(runtime, fuseHigh.set, 0, *sampler, easu);
    }

    void dispatch(
        vk::CommandBuffer command,
        Pass& pass,
        uint32_t groupsX,
        uint32_t groupsY,
        const void* push,
        uint32_t pushSize
    ) {
        command.bindPipeline(
            vk::PipelineBindPoint::eCompute, *pass.pipeline, runtime.dld);
        command.bindDescriptorSets(
            vk::PipelineBindPoint::eCompute, *pass.pipelineLayout, 0,
            { pass.set }, {}, runtime.dld);
        command.pushConstants(
            *pass.pipelineLayout, vk::ShaderStageFlagBits::eCompute,
            0, pushSize, push, runtime.dld);
        command.dispatch(groupsX, groupsY, 1, runtime.dld);
        bufferBarrier(command, runtime);
    }

    bool record(
        vk::CommandBuffer command,
        const GateFeatureInputs& inputs,
        std::string& error
    ) {
        if (!resourcesReady) {
            error = "gate feature pass is not ready";
            return false;
        }
        vk::ImageView low = inputs.low;
        vk::ImageView easu = inputs.easu;
        bool swap = inputs.swapRedBlue;
        if (!low && !easu && uploaded) {
            low = *lowImage.view;
            easu = *easuImage.view;
            swap = false;
        }
        if (!low || !easu) {
            error = "gate feature pass needs low and EASU image views";
            return false;
        }
        updateInputs(low, easu);

        const uint32_t lowX = (lowWidth + 7) / 8;
        const uint32_t lowY = (lowHeight + 7) / 8;
        const uint32_t highWidth = lowWidth * 2;
        const uint32_t highHeight = lowHeight * 2;
        const uint32_t highX = (highWidth + 7) / 8;
        const uint32_t highY = (highHeight + 7) / 8;

        const DimsPush highZeroDims{highWidth, highHeight, 0, 0};
        const Gaussian lowGaussian = gaussianWeights(1.0F);
        const Gaussian highGaussian = gaussianWeights(1.5F);
        BlurPush lowBlur{
            lowWidth, lowHeight, lowGaussian.radius, swap ? 1U : 0U, {}
        };
        std::memcpy(lowBlur.weights, lowGaussian.weights,
            sizeof(lowBlur.weights));
        BlurPush highBlur{
            highWidth, highHeight, highGaussian.radius, swap ? 1U : 0U, {}
        };
        std::memcpy(highBlur.weights, highGaussian.weights,
            sizeof(highBlur.weights));
        const TilePush tilePush{lowWidth, lowHeight, tile, 0};
        const BicubicPush bicubicPush{
            lowWidth, lowHeight, highWidth, highHeight
        };

        dispatch(command, fuseLow, lowX, lowY, &lowBlur,
            sizeof(lowBlur));
        dispatch(command, fuseHigh, highX, highY, &highBlur,
            sizeof(highBlur));
        dispatch(command, bicubic, highX, highY, &bicubicPush,
            sizeof(bicubicPush));
        dispatch(command, diffGrad, highX, highY, &highZeroDims,
            sizeof(highZeroDims));
        dispatch(command, reduceStats, static_cast<uint32_t>(tiles.size()),
            1, &tilePush, sizeof(tilePush));
        dispatch(command, reducePct, static_cast<uint32_t>(tiles.size()),
            1, &tilePush, sizeof(tilePush));
        hostBarrier(command, runtime);
        return true;
    }

    bool uploadInputs(
        const uint8_t* lowRgba,
        const uint8_t* easuRgba,
        std::string& error
    ) {
        try {
            if (!lowRgba || !easuRgba)
                throw std::runtime_error("missing gate input bytes");
            const auto lowSize =
                static_cast<size_t>(lowWidth) * lowHeight * 4;
            const auto highSize =
                static_cast<size_t>(lowWidth) * lowHeight * 4 * 4;
            const vk::Extent2D lowExtent{lowWidth, lowHeight};
            const vk::Extent2D highExtent{lowWidth * 2, lowHeight * 2};
            const auto usage = vk::ImageUsageFlagBits::eTransferDst |
                vk::ImageUsageFlagBits::eSampled;
            // The standalone path treats uploadInputs as a fresh upload.
            runtime.device->waitIdle(runtime.dld);
            lowImage = createImage(runtime, lowExtent,
                vk::Format::eR8G8B8A8Unorm, usage);
            easuImage = createImage(runtime, highExtent,
                vk::Format::eR8G8B8A8Unorm, usage);

            Buffer lowStaging = createBuffer(runtime, lowSize,
                vk::BufferUsageFlagBits::eTransferSrc, true, lowRgba);
            Buffer highStaging = createBuffer(runtime, highSize,
                vk::BufferUsageFlagBits::eTransferSrc, true, easuRgba);

            auto commandPool = vkutil::createCommandPool(
                runtime.dld, *runtime.device, runtime.queueFamily, true);
            auto command = vkutil::createCommandBuffer(
                runtime.dld, *runtime.device, *commandPool);
            auto fence = vkutil::createFence(runtime.dld, *runtime.device);
            command->begin(
                { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
                runtime.dld);
            const auto copy = [&](Image& image, Buffer& staging) {
                imageBarrier(runtime, *command, *image.image,
                    vk::ImageLayout::eUndefined,
                    vk::ImageLayout::eTransferDstOptimal,
                    {}, vk::AccessFlagBits::eTransferWrite,
                    vk::PipelineStageFlagBits::eTopOfPipe,
                    vk::PipelineStageFlagBits::eTransfer);
                const vk::BufferImageCopy region{
                    .imageSubresource = {
                        .aspectMask = vk::ImageAspectFlagBits::eColor,
                        .mipLevel = 0,
                        .baseArrayLayer = 0,
                        .layerCount = 1
                    },
                    .imageExtent = { image.extent.width,
                        image.extent.height, 1 }
                };
                command->copyBufferToImage(*staging.buffer, *image.image,
                    vk::ImageLayout::eTransferDstOptimal, { region },
                    runtime.dld);
                imageBarrier(runtime, *command, *image.image,
                    vk::ImageLayout::eTransferDstOptimal,
                    vk::ImageLayout::eShaderReadOnlyOptimal,
                    vk::AccessFlagBits::eTransferWrite,
                    vk::AccessFlagBits::eShaderRead,
                    vk::PipelineStageFlagBits::eTransfer,
                    vk::PipelineStageFlagBits::eComputeShader);
            };
            copy(lowImage, lowStaging);
            copy(easuImage, highStaging);
            command->end(runtime.dld);
            runtime.queue.submit({{
                .commandBufferCount = 1,
                .pCommandBuffers = &*command
            }}, *fence, runtime.dld);
            if (runtime.device->waitForFences(
                    *fence, true, UINT64_MAX, runtime.dld) !=
                vk::Result::eSuccess)
                throw std::runtime_error("gate input upload fence failed");
            uploaded = true;
            return true;
        } catch (const std::exception& exception) {
            error = exception.what();
            return false;
        }
    }

    bool read(std::vector<float>& features, std::string& error)
    {
        if (!resourcesReady) {
            error = "gate feature pass is not ready";
            return false;
        }
        features.resize(tiles.size() * kFeatureCount);
        void* mapped{};
        if (runtime.device->mapMemory(
                *featureBuffer.memory, 0, featureBuffer.size, {},
                &mapped, runtime.dld) != vk::Result::eSuccess) {
            error = "cannot map gate features";
            return false;
        }
        std::memcpy(features.data(), mapped,
            features.size() * sizeof(float));
        runtime.device->unmapMemory(*featureBuffer.memory, runtime.dld);
        return true;
    }
};

GateFeaturePass::GateFeaturePass(
    Runtime& runtime,
    uint32_t lowWidth,
    uint32_t lowHeight,
    uint32_t tile
)
    : impl_{std::make_unique<Impl>(runtime, lowWidth, lowHeight, tile)}
{
}

GateFeaturePass::~GateFeaturePass() = default;

const std::vector<GateTile>& GateFeaturePass::tiles() const
{
    return impl_->tiles;
}

uint32_t GateFeaturePass::tileCount() const
{
    return static_cast<uint32_t>(impl_->tiles.size());
}

uint32_t GateFeaturePass::lowWidth() const
{
    return impl_->lowWidth;
}

uint32_t GateFeaturePass::lowHeight() const
{
    return impl_->lowHeight;
}

uint32_t GateFeaturePass::tile() const
{
    return impl_->tile;
}

void GateFeaturePass::resize(
    uint32_t lowWidth,
    uint32_t lowHeight,
    uint32_t tile
)
{
    auto& impl = *impl_;
    if (lowWidth == impl.lowWidth && lowHeight == impl.lowHeight &&
        tile == impl.tile)
        return;
    impl.runtime.device->waitIdle(impl.runtime.dld);
    impl.destroyUploadedImages();
    impl.destroyBuffers();
    impl.setGeometry(lowWidth, lowHeight, tile);
    impl.createResources();
}

bool GateFeaturePass::uploadInputs(
    const uint8_t* lowRgba,
    const uint8_t* easuRgba,
    std::string& error
)
{
    return impl_->uploadInputs(lowRgba, easuRgba, error);
}

bool GateFeaturePass::record(
    vk::CommandBuffer command,
    const GateFeatureInputs& inputs,
    std::string& error
)
{
    return impl_->record(command, inputs, error);
}

bool GateFeaturePass::read(
    std::vector<float>& features,
    std::string& error
)
{
    return impl_->read(features, error);
}

bool extractGateFeatures(
    Runtime& runtime,
    const uint8_t* lowRgba,
    uint32_t lowWidth,
    uint32_t lowHeight,
    const uint8_t* easuRgba,
    uint32_t highWidth,
    uint32_t highHeight,
    uint32_t tile,
    std::vector<float>& features,
    std::vector<GateTile>& tiles,
    std::string& error,
    double* gpuMilliseconds
) {
    try {
        if (!lowRgba || !easuRgba || lowWidth == 0 || lowHeight == 0 ||
            tile == 0 || highWidth != lowWidth * 2 ||
            highHeight != lowHeight * 2)
            throw std::runtime_error(
                "gate features need non-zero 2x low/EASU images");
        GateFeaturePass pass(runtime, lowWidth, lowHeight, tile);
        if (!pass.uploadInputs(lowRgba, easuRgba, error))
            return false;

        auto commandPool = vkutil::createCommandPool(
            runtime.dld, *runtime.device, runtime.queueFamily, true);
        auto command = vkutil::createCommandBuffer(
            runtime.dld, *runtime.device, *commandPool);
        auto fence = vkutil::createFence(runtime.dld, *runtime.device);
        vk::UniqueQueryPool queryPool;
        if (gpuMilliseconds != nullptr) {
            const auto queueProperties =
                runtime.physical.getQueueFamilyProperties(runtime.dld);
            if (queueProperties[runtime.queueFamily].timestampValidBits != 0)
                queryPool = runtime.device->createQueryPoolUnique({
                    .queryType = vk::QueryType::eTimestamp,
                    .queryCount = 2
                }, nullptr, runtime.dld);
        }

        command->begin(
            { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
            runtime.dld);
        if (queryPool) {
            command->resetQueryPool(*queryPool, 0, 2, runtime.dld);
            command->writeTimestamp(
                vk::PipelineStageFlagBits::eTopOfPipe,
                *queryPool, 0, runtime.dld);
        }
        if (!pass.record(*command, {}, error)) {
            command->end(runtime.dld);
            return false;
        }
        if (queryPool)
            command->writeTimestamp(
                vk::PipelineStageFlagBits::eBottomOfPipe,
                *queryPool, 1, runtime.dld);
        command->end(runtime.dld);

        runtime.device->resetFences(*fence, runtime.dld);
        runtime.queue.submit({{
            .commandBufferCount = 1,
            .pCommandBuffers = &*command
        }}, *fence, runtime.dld);
        if (runtime.device->waitForFences(
                *fence, true, UINT64_MAX, runtime.dld) !=
            vk::Result::eSuccess)
            throw std::runtime_error("gate feature fence wait failed");

        if (!pass.read(features, error))
            return false;
        tiles = pass.tiles();
        if (gpuMilliseconds != nullptr) {
            *gpuMilliseconds = 0.0;
            if (queryPool) {
                std::array<uint64_t, 2> timestamps{};
                if (runtime.device->getQueryPoolResults(
                        *queryPool, 0, 2, sizeof(timestamps),
                        timestamps.data(), sizeof(uint64_t),
                        vk::QueryResultFlagBits::e64,
                        runtime.dld) == vk::Result::eSuccess)
                    *gpuMilliseconds =
                        static_cast<double>(timestamps[1] - timestamps[0]) *
                        runtime.timestampPeriod / 1.0e6;
            }
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

} // namespace openfg::scaler
