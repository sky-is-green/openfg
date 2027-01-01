/* SPDX-License-Identifier: MIT */

#include "hybrid.hpp"

#include "scaler/gate/gate_features.hpp"
#include "scaler/gate/gate_model.hpp"
#include "openfg_shaders.hpp"
#include "scaler/upscale/easu.hpp"
#include "scaler/upscale/neural_tiled.hpp"
#include "vkutil/vkutil.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <chrono>
#include <deque>
#include <queue>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace openfg::scaler {
namespace {

bool isSdrFormat(vk::Format format)
{
    return format == vk::Format::eR8G8B8A8Unorm ||
        format == vk::Format::eB8G8R8A8Unorm;
}

struct MaskPush {
    uint32_t width;
    uint32_t height;
    uint32_t blocksX;
    uint32_t activeOffset;
};

struct CompositePush {
    uint32_t highWidth;
    uint32_t highHeight;
    uint32_t lowWidth;
    uint32_t lowHeight;
    uint32_t tileSize;
    uint32_t blocksX;
    uint32_t blocksY;
    uint32_t yellowWordOffset;
    uint32_t debugTiles;
    uint32_t scale;
    float detailGain;
    float neuralSharpen;
};

struct CompositeActivePush {
    uint32_t highWidth;
    uint32_t highHeight;
    uint32_t lowWidth;
    uint32_t lowHeight;
    uint32_t blocksX;
    uint32_t activeOffset;
    uint32_t scale;
    float detailGain;
    float neuralSharpen;
};

vk::UniquePipeline makePipeline(
    Runtime& runtime,
    const vk::PipelineLayout& layout,
    const char* name
) {
    const auto code = openfg::embeddedShader(name);
    if (code.empty())
        throw std::runtime_error(
            "missing embedded shader " + std::string(name));
    auto module =
        vkutil::createShaderModule(runtime.dld, *runtime.device, code);
    const vk::ComputePipelineCreateInfo info{
        .stage = {
            .stage = vk::ShaderStageFlagBits::eCompute,
            .module = *module,
            .pName = "main"
        },
        .layout = layout
    };
    auto result = runtime.device->createComputePipelineUnique(
        nullptr, info, nullptr, runtime.dld);
    if (result.result != vk::Result::eSuccess)
        throw std::runtime_error(
            "pipeline creation failed for " + std::string(name));
    return std::move(result.value);
}

vk::DescriptorSetLayoutBinding storageBinding(uint32_t binding)
{
    return {
        .binding = binding,
        .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

        .stageFlags = vk::ShaderStageFlagBits::eCompute
    };
}

void memoryBarrier(
    Runtime& runtime,
    vk::CommandBuffer command,
    vk::AccessFlags src,
    vk::AccessFlags dst
) {
    const vk::MemoryBarrier barrier{
        .srcAccessMask = src,
        .dstAccessMask = dst
    };
    command.pipelineBarrier(
        vk::PipelineStageFlagBits::eComputeShader,
        vk::PipelineStageFlagBits::eComputeShader,
        {}, { barrier }, {}, {}, runtime.dld);
}

std::pair<vk::UniqueBuffer, vk::UniqueDeviceMemory> createStorageBuffer(
    Runtime& runtime,
    vk::DeviceSize size
) {
    const vk::BufferCreateInfo info{
        .size = size,
        .usage = vk::BufferUsageFlagBits::eStorageBuffer,
        .sharingMode = vk::SharingMode::eExclusive
    };
    auto buffer =
        runtime.device->createBufferUnique(info, nullptr, runtime.dld);
    const auto requirements =
        runtime.device->getBufferMemoryRequirements(*buffer, runtime.dld);
    auto memory = vkutil::allocateMemory(runtime.dld, *runtime.device,
        runtime.physical, requirements.size, requirements.memoryTypeBits,
        false);
    runtime.device->bindBufferMemory(*buffer, *memory, 0, runtime.dld);
    return { std::move(buffer), std::move(memory) };
}

std::pair<vk::UniqueImage, vk::UniqueDeviceMemory> createStorageImage(
    Runtime& runtime,
    vk::Extent2D extent,
    vk::Format format,
    vk::ImageUsageFlags usage
) {
    auto image = vkutil::createImage(
        runtime.dld, *runtime.device, extent, format, 1, usage);
    const auto requirements =
        runtime.device->getImageMemoryRequirements(*image, runtime.dld);
    auto memory = vkutil::allocateMemory(runtime.dld, *runtime.device,
        runtime.physical, requirements.size, requirements.memoryTypeBits,
        false);
    runtime.device->bindImageMemory(*image, *memory, 0, runtime.dld);
    return { std::move(image), std::move(memory) };
}

/// Low-resolution mask core + blur passes and the high-resolution composite.
class MaskRenderer {
public:
    struct Buffer {
        vk::UniqueBuffer buffer;
        vk::UniqueDeviceMemory memory;
        vk::DeviceSize size{};
        void* mapped{};
    };

    struct Slot {
        Buffer mask;
        Buffer active;
        Buffer indirectBase;
        Buffer indirectExpanded;
        Buffer core;
        Buffer alpha;
        vk::UniqueImage finalImage;
        vk::UniqueDeviceMemory finalMemory;
        vk::UniqueImageView finalView;
        vk::DescriptorSet coreSet{};
        vk::DescriptorSet blurSet{};
        vk::DescriptorSet compositeSet{};
        vk::DescriptorSet compositeActiveSet{};
        bool initialized{};
    };

    MaskRenderer(Runtime& runtime, uint32_t tileSize, uint32_t ringSize = 1)
        : runtime_{runtime}, tileSize_{tileSize},
          frameRingSize_{std::max<uint32_t>(1, ringSize)}
    {
        sampler_ = vkutil::createSampler(
            runtime_.dld, *runtime_.device,
            vk::SamplerAddressMode::eClampToEdge,
            vk::CompareOp::eNever, false);
        auto core = vkutil::createLayout(
            runtime_.dld, *runtime_.device,
            { storageBinding(0), storageBinding(1), storageBinding(2) },
            sizeof(MaskPush));
        coreLayout_ = std::move(core.first);
        corePipelineLayout_ = std::move(core.second);
        auto blur = vkutil::createLayout(
            runtime_.dld, *runtime_.device,
            { storageBinding(0), storageBinding(1), storageBinding(2),
                storageBinding(3) },
            sizeof(MaskPush));
        blurLayout_ = std::move(blur.first);
        blurPipelineLayout_ = std::move(blur.second);
        const std::array<vk::DescriptorSetLayoutBinding, 5> compositeBindings{{
            { .binding = 0,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 2,
                .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 3,
                .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 4,
                .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute }
        }};
        auto compositeFull = vkutil::createLayout(
            runtime_.dld, *runtime_.device,
            { compositeBindings.begin(), compositeBindings.end() },
            sizeof(CompositePush));
        compositeLayout_ = std::move(compositeFull.first);
        compositePipelineLayout_ = std::move(compositeFull.second);
        auto compositeActive = vkutil::createLayout(
            runtime_.dld, *runtime_.device,
            { compositeBindings.begin(), compositeBindings.end() },
            sizeof(CompositeActivePush));
        compositeActiveLayout_ = std::move(compositeActive.first);
        compositeActivePipelineLayout_ = std::move(compositeActive.second);
        corePipeline_ = makePipeline(
            runtime_, *corePipelineLayout_, "hybrid_mask_core");
        blurPipeline_ = makePipeline(
            runtime_, *blurPipelineLayout_, "hybrid_mask_blur");
        compositePipeline_ = makePipeline(
            runtime_, *compositePipelineLayout_, "hybrid_composite");
        compositeActivePipeline_ = makePipeline(
            runtime_, *compositeActivePipelineLayout_,
            "hybrid_composite_active");
    }

    ~MaskRenderer()
    {
        if (runtime_.device)
            runtime_.device->waitIdle(runtime_.dld);
        destroyResources();
    }

    Buffer createMappedBuffer(
        vk::DeviceSize size,
        vk::BufferUsageFlags usage
    ) {
        auto [buffer, memory] = vkutil::createBuffer(
            runtime_.dld, *runtime_.device, runtime_.physical,
            usage, nullptr, static_cast<size_t>(size));
        Buffer result;
        result.buffer = std::move(buffer);
        result.memory = std::move(memory);
        result.size = size;
        if (runtime_.device->mapMemory(
                *result.memory, 0, size, {}, &result.mapped,
                runtime_.dld) != vk::Result::eSuccess)
            throw std::runtime_error("cannot map hybrid mask buffer");
        return result;
    }

    Buffer createDeviceBuffer(vk::DeviceSize size) {
        auto [buffer, memory] = createStorageBuffer(runtime_, size);
        Buffer result;
        result.buffer = std::move(buffer);
        result.memory = std::move(memory);
        result.size = size;
        return result;
    }

    void resize(vk::Extent2D low, vk::Extent2D high, uint32_t scale)
    {
        if (low == lowExtent_ && high == highExtent_ &&
            scale == scale_ && resourcesReady_)
            return;
        runtime_.device->waitIdle(runtime_.dld);
        destroyResources();
        lowExtent_ = low;
        highExtent_ = high;
        scale_ = scale;
        blocksX_ = (low.width + 7) / 8;
        blocksY_ = (low.height + 7) / 8;
        blockCount_ = blocksX_ * blocksY_;
        maskWords_ = (blockCount_ + 31) / 32;
        const auto maskSize = static_cast<vk::DeviceSize>(maskWords_ * 2) *
            sizeof(uint32_t);

        const std::array<vk::DescriptorPoolSize, 3> sizes{{
            { .type = vk::DescriptorType::eStorageBuffer,
                .descriptorCount = 12 * frameRingSize_ },
            { .type = vk::DescriptorType::eCombinedImageSampler,
                .descriptorCount = 4 * frameRingSize_ },
            { .type = vk::DescriptorType::eStorageImage,
                .descriptorCount = 2 * frameRingSize_ }
        }};
        pool_ = runtime_.device->createDescriptorPoolUnique({
            .maxSets = 4 * frameRingSize_,
            .poolSizeCount = static_cast<uint32_t>(sizes.size()),
            .pPoolSizes = sizes.data()
        }, nullptr, runtime_.dld);
        std::vector<vk::DescriptorSetLayout> layouts;
        layouts.reserve(4 * frameRingSize_);
        for (uint32_t i = 0; i < frameRingSize_; ++i) {
            layouts.push_back(*coreLayout_);
            layouts.push_back(*blurLayout_);
            layouts.push_back(*compositeLayout_);
            layouts.push_back(*compositeActiveLayout_);
        }
        const auto sets = runtime_.device->allocateDescriptorSets({
            .descriptorPool = *pool_,
            .descriptorSetCount = static_cast<uint32_t>(layouts.size()),
            .pSetLayouts = layouts.data()
        }, runtime_.dld);

        slots_.resize(frameRingSize_);
        const auto lowSize = static_cast<vk::DeviceSize>(
            static_cast<size_t>(low.width) * low.height * sizeof(float));
        for (uint32_t index = 0; index < frameRingSize_; ++index) {
            Slot& slot = slots_[index];
            slot.coreSet = sets[index * 4 + 0];
            slot.blurSet = sets[index * 4 + 1];
            slot.compositeSet = sets[index * 4 + 2];
            slot.compositeActiveSet = sets[index * 4 + 3];
            slot.mask = createMappedBuffer(maskSize,
                vk::BufferUsageFlagBits::eStorageBuffer);
            const auto activeSize =
                static_cast<vk::DeviceSize>(blockCount_ * 2) *
                sizeof(uint32_t);
            slot.active = createMappedBuffer(activeSize,
                vk::BufferUsageFlagBits::eStorageBuffer);
            slot.indirectBase = createMappedBuffer(
                3 * sizeof(uint32_t),
                vk::BufferUsageFlagBits::eIndirectBuffer);
            slot.indirectExpanded = createMappedBuffer(
                3 * sizeof(uint32_t),
                vk::BufferUsageFlagBits::eIndirectBuffer);
            slot.core = createDeviceBuffer(lowSize);
            slot.alpha = createDeviceBuffer(lowSize);

            auto output = createStorageImage(runtime_, high,
                vk::Format::eR32G32B32A32Sfloat,
                vk::ImageUsageFlagBits::eStorage |
                vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferDst);
            slot.finalImage = std::move(output.first);
            slot.finalMemory = std::move(output.second);
            slot.finalView = vkutil::createImageView(
                runtime_.dld, *runtime_.device, *slot.finalImage,
                vk::Format::eR32G32B32A32Sfloat, 1);

            const vk::DescriptorBufferInfo coreInfo{
                .buffer = *slot.core.buffer, .offset = 0,
                .range = VK_WHOLE_SIZE
            };
            const vk::DescriptorBufferInfo alphaInfo{
                .buffer = *slot.alpha.buffer, .offset = 0,
                .range = VK_WHOLE_SIZE
            };
            const vk::DescriptorBufferInfo maskInfo{
                .buffer = *slot.mask.buffer, .offset = 0,
                .range = VK_WHOLE_SIZE
            };
            const vk::DescriptorBufferInfo activeInfo{
                .buffer = *slot.active.buffer, .offset = 0,
                .range = VK_WHOLE_SIZE
            };
            const vk::DescriptorImageInfo outputInfo{
                .imageView = *slot.finalView,
                .imageLayout = vk::ImageLayout::eGeneral
            };
            const std::array<vk::WriteDescriptorSet, 13> writes{{
                { .dstSet = slot.coreSet, .dstBinding = 0,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &coreInfo },
                { .dstSet = slot.coreSet, .dstBinding = 1,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &maskInfo },
                { .dstSet = slot.coreSet, .dstBinding = 2,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &activeInfo },
                { .dstSet = slot.blurSet, .dstBinding = 0,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &coreInfo },
                { .dstSet = slot.blurSet, .dstBinding = 1,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &alphaInfo },
                { .dstSet = slot.blurSet, .dstBinding = 2,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &maskInfo },
                { .dstSet = slot.blurSet, .dstBinding = 3,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &activeInfo },
                { .dstSet = slot.compositeSet, .dstBinding = 2,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &alphaInfo },
                { .dstSet = slot.compositeSet, .dstBinding = 3,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageImage,
                    .pImageInfo = &outputInfo },
                { .dstSet = slot.compositeSet, .dstBinding = 4,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &maskInfo },
                { .dstSet = slot.compositeActiveSet, .dstBinding = 2,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &alphaInfo },
                { .dstSet = slot.compositeActiveSet, .dstBinding = 3,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageImage,
                    .pImageInfo = &outputInfo },
                { .dstSet = slot.compositeActiveSet, .dstBinding = 4,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &activeInfo }
            }};
            runtime_.device->updateDescriptorSets(
                static_cast<uint32_t>(writes.size()), writes.data(),
                0, nullptr, runtime_.dld);
            slot.initialized = false;
        }
        currentSlot_ = 0;
        resourcesReady_ = true;
    }

    void record(
        vk::CommandBuffer command,
        const std::vector<uint32_t>& selected,
        vk::Image easuImage,
        vk::ImageView easuView,
        vk::ImageView neuralView,
        bool debugTiles,
        const std::vector<uint32_t>* debugMoving = nullptr,
        float detailGain = 1.0F,
        float neuralSharpen = 0.0F,
        uint32_t slotIndex = 0
    ) {
        if (slots_.empty())
            return;
        currentSlot_ = slotIndex % slots_.size();
        Slot& slot = slots_[currentSlot_];
        std::vector<uint32_t> maskWords(maskWords_ * 2, 0U);
        const uint32_t tilesX = (lowExtent_.width + tileSize_ - 1) / tileSize_;
        const uint32_t tilesY = (lowExtent_.height + tileSize_ - 1) / tileSize_;
        const auto markTiles = [&](const std::vector<uint32_t>& tiles,
                                   uint32_t wordOffset) {
            for (const uint32_t index : tiles) {
                const uint32_t tx = index % tilesX;
                const uint32_t ty = index / tilesX;
                if (ty >= tilesY)
                    continue;
                const uint32_t x0 = tx * tileSize_;
                const uint32_t y0 = ty * tileSize_;
                const uint32_t x1 = std::min(lowExtent_.width, x0 + tileSize_);
                const uint32_t y1 = std::min(lowExtent_.height, y0 + tileSize_);
                const uint32_t bx0 = x0 / 8;
                const uint32_t by0 = y0 / 8;
                const uint32_t bx1 = std::min(blocksX_, (x1 + 7) / 8);
                const uint32_t by1 = std::min(blocksY_, (y1 + 7) / 8);
                for (uint32_t by = by0; by < by1; ++by) {
                    for (uint32_t bx = bx0; bx < bx1; ++bx) {
                        const uint32_t block = by * blocksX_ + bx;
                        maskWords[wordOffset + (block >> 5)] |=
                            1U << (block & 31U);
                    }
                }
            }
        };
        markTiles(selected, 0U);
        if (debugMoving)
            markTiles(*debugMoving, maskWords_);
        std::memcpy(slot.mask.mapped, maskWords.data(), slot.mask.size);

        std::vector<uint8_t> baseMask(blockCount_, 0U);
        for (uint32_t i = 0; i < maskWords_; ++i)
            for (uint32_t bit = 0; bit < 32U; ++bit) {
                const uint32_t block = i * 32U + bit;
                if (block < blockCount_ &&
                    (maskWords[i] & (1U << bit)))
                    baseMask[block] = 1U;
            }
        std::vector<uint8_t> expandedMask = baseMask;
        std::vector<uint32_t> baseList;
        std::vector<uint32_t> expandedList;
        baseList.reserve(blockCount_);
        for (uint32_t by = 0; by < blocksY_; ++by) {
            for (uint32_t bx = 0; bx < blocksX_; ++bx) {
                const uint32_t block = by * blocksX_ + bx;
                if (!baseMask[block])
                    continue;
                baseList.push_back(block);
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = int(bx) + dx;
                        const int ny = int(by) + dy;
                        if (nx < 0 || ny < 0 ||
                            nx >= int(blocksX_) || ny >= int(blocksY_))
                            continue;
                        expandedMask[uint32_t(ny) * blocksX_ +
                            uint32_t(nx)] = 1U;
                    }
                }
            }
        }
        for (uint32_t by = 0; by < blocksY_; ++by)
            for (uint32_t bx = 0; bx < blocksX_; ++bx) {
                const uint32_t block = by * blocksX_ + bx;
                if (expandedMask[block])
                    expandedList.push_back(block);
            }
        auto* active = static_cast<uint32_t*>(slot.active.mapped);
        if (!baseList.empty()) {
            std::memcpy(active, baseList.data(),
                baseList.size() * sizeof(uint32_t));
            std::memcpy(active + blockCount_, expandedList.data(),
                expandedList.size() * sizeof(uint32_t));
        }
        auto* baseCmd = static_cast<uint32_t*>(slot.indirectBase.mapped);
        baseCmd[0] = static_cast<uint32_t>(baseList.size());
        baseCmd[1] = 1U;
        baseCmd[2] = 1U;
        auto* expandedCmd =
            static_cast<uint32_t*>(slot.indirectExpanded.mapped);
        expandedCmd[0] = static_cast<uint32_t>(expandedList.size());
        expandedCmd[1] = 1U;
        expandedCmd[2] = 1U;

        const vk::ImageLayout readLayout = runtime_.imageReadLayout;
        const bool generalLayout = readLayout == vk::ImageLayout::eGeneral;
        const vk::PipelineStageFlags initSrcStage = slot.initialized
            ? (generalLayout
                ? vk::PipelineStageFlags{vk::PipelineStageFlagBits::eComputeShader}
                : vk::PipelineStageFlags{vk::PipelineStageFlagBits::eFragmentShader})
            : vk::PipelineStageFlags{vk::PipelineStageFlagBits::eTopOfPipe};
        const vk::PipelineStageFlags endDstStage = generalLayout
            ? vk::PipelineStageFlags{vk::PipelineStageFlagBits::eComputeShader}
            : vk::PipelineStageFlags{vk::PipelineStageFlagBits::eFragmentShader};
        const vk::DescriptorImageInfo easuInfo{
            .sampler = *sampler_,
            .imageView = easuView,
            .imageLayout = readLayout
        };
        const vk::DescriptorImageInfo neuralInfo{
            .sampler = *sampler_,
            .imageView = neuralView,
            .imageLayout = readLayout
        };
        const std::array<vk::WriteDescriptorSet, 4> imageWrites{{
            { .dstSet = slot.compositeSet, .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .pImageInfo = &easuInfo },
            { .dstSet = slot.compositeSet, .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .pImageInfo = &neuralInfo },
            { .dstSet = slot.compositeActiveSet, .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .pImageInfo = &easuInfo },
            { .dstSet = slot.compositeActiveSet, .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .pImageInfo = &neuralInfo }
        }};
        runtime_.device->updateDescriptorSets(
            static_cast<uint32_t>(imageWrites.size()), imageWrites.data(),
            0, nullptr, runtime_.dld);
        const auto barrier = [&](vk::Image image, vk::ImageLayout oldLayout,
                                 vk::ImageLayout newLayout,
                                 vk::AccessFlags srcAccess,
                                 vk::AccessFlags dstAccess,
                                 vk::PipelineStageFlags srcStage,
                                 vk::PipelineStageFlags dstStage) {
            const vk::ImageMemoryBarrier info{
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
                srcStage, dstStage, {}, {}, {}, { info }, runtime_.dld);
        };

        const auto dispatchCoreBlur = [&]() {
            const MaskPush push{
                lowExtent_.width, lowExtent_.height, blocksX_, blockCount_
            };
            const auto dispatch = [&](const vk::Pipeline& pipeline,
                                      const vk::PipelineLayout& layout,
                                      vk::DescriptorSet set) {
                command.bindPipeline(vk::PipelineBindPoint::eCompute,
                    pipeline, runtime_.dld);
                command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                    layout, 0, { set }, {}, runtime_.dld);
                command.pushConstants(layout,
                    vk::ShaderStageFlagBits::eCompute, 0, sizeof(push),
                    &push, runtime_.dld);
                command.dispatchIndirect(*slot.indirectExpanded.buffer, 0,
                    runtime_.dld);
                memoryBarrier(runtime_, command,
                    vk::AccessFlagBits::eShaderWrite,
                    vk::AccessFlagBits::eShaderRead |
                        vk::AccessFlagBits::eShaderWrite);
            };
            dispatch(*corePipeline_, *corePipelineLayout_, slot.coreSet);
            dispatch(*blurPipeline_, *blurPipelineLayout_, slot.blurSet);
        };

        const bool fullDebug = debugTiles;
        if (!fullDebug && !baseList.empty()) {
            barrier(easuImage,
                readLayout,
                vk::ImageLayout::eTransferSrcOptimal,
                vk::AccessFlagBits::eShaderRead,
                vk::AccessFlagBits::eTransferRead,
                vk::PipelineStageFlagBits::eComputeShader,
                vk::PipelineStageFlagBits::eTransfer);
            barrier(*slot.finalImage,
                slot.initialized ? readLayout
                                 : vk::ImageLayout::eUndefined,
                vk::ImageLayout::eTransferDstOptimal,
                slot.initialized ? vk::AccessFlags{vk::AccessFlagBits::eShaderRead}
                                 : vk::AccessFlags{},
                vk::AccessFlagBits::eTransferWrite,
                initSrcStage,
                vk::PipelineStageFlagBits::eTransfer);
            const vk::ImageCopy region{
                .srcSubresource = {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .mipLevel = 0,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                },
                .srcOffset = {},
                .dstSubresource = {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .mipLevel = 0,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                },
                .dstOffset = {},
                .extent = { highExtent_.width, highExtent_.height, 1 }
            };
            command.copyImage(easuImage,
                vk::ImageLayout::eTransferSrcOptimal,
                *slot.finalImage, vk::ImageLayout::eTransferDstOptimal,
                { region }, runtime_.dld);
            barrier(easuImage,
                vk::ImageLayout::eTransferSrcOptimal,
                readLayout,
                vk::AccessFlagBits::eTransferRead,
                vk::AccessFlagBits::eShaderRead,
                vk::PipelineStageFlagBits::eTransfer,
                vk::PipelineStageFlagBits::eComputeShader);
            barrier(*slot.finalImage,
                vk::ImageLayout::eTransferDstOptimal,
                vk::ImageLayout::eGeneral,
                vk::AccessFlagBits::eTransferWrite,
                vk::AccessFlagBits::eShaderWrite,
                vk::PipelineStageFlagBits::eTransfer,
                vk::PipelineStageFlagBits::eComputeShader);
            dispatchCoreBlur();
            const CompositeActivePush compositePush{
                highExtent_.width, highExtent_.height,
                lowExtent_.width, lowExtent_.height,
                blocksX_, 0U, scale_, detailGain, neuralSharpen
            };
            command.bindPipeline(vk::PipelineBindPoint::eCompute,
                *compositeActivePipeline_, runtime_.dld);
            command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                *compositeActivePipelineLayout_, 0,
                { slot.compositeActiveSet }, {}, runtime_.dld);
            command.pushConstants(*compositeActivePipelineLayout_,
                vk::ShaderStageFlagBits::eCompute, 0, sizeof(compositePush),
                &compositePush, runtime_.dld);
            command.dispatchIndirect(*slot.indirectBase.buffer, 0, runtime_.dld);
            barrier(*slot.finalImage,
                vk::ImageLayout::eGeneral,
                readLayout,
                vk::AccessFlagBits::eShaderWrite,
                vk::AccessFlagBits::eShaderRead,
                vk::PipelineStageFlagBits::eComputeShader,
                endDstStage);
            slot.initialized = true;
            return;
        }

        barrier(*slot.finalImage,
            slot.initialized ? readLayout
                             : vk::ImageLayout::eUndefined,
            vk::ImageLayout::eGeneral,
            slot.initialized ? vk::AccessFlags{vk::AccessFlagBits::eShaderRead}
                             : vk::AccessFlags{},
            vk::AccessFlagBits::eShaderWrite,
            initSrcStage,
            vk::PipelineStageFlagBits::eComputeShader);
        if (!baseList.empty())
            dispatchCoreBlur();
        CompositePush compositePush{};
        compositePush.highWidth = highExtent_.width;
        compositePush.highHeight = highExtent_.height;
        compositePush.lowWidth = lowExtent_.width;
        compositePush.lowHeight = lowExtent_.height;
        compositePush.tileSize = tileSize_;
        compositePush.blocksX = blocksX_;
        compositePush.blocksY = blocksY_;
        compositePush.yellowWordOffset = maskWords_;
        compositePush.debugTiles = debugTiles ? 1U : 0U;
        compositePush.scale = scale_;
        compositePush.detailGain = detailGain;
        compositePush.neuralSharpen = neuralSharpen;
        command.bindPipeline(vk::PipelineBindPoint::eCompute,
            *compositePipeline_, runtime_.dld);
        command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
            *compositePipelineLayout_, 0, { slot.compositeSet }, {},
            runtime_.dld);
        command.pushConstants(*compositePipelineLayout_,
            vk::ShaderStageFlagBits::eCompute, 0, sizeof(compositePush),
            &compositePush, runtime_.dld);
        command.dispatch((highExtent_.width + 7) / 8,
            (highExtent_.height + 7) / 8, 1, runtime_.dld);
        barrier(*slot.finalImage,
            vk::ImageLayout::eGeneral,
            readLayout,
            vk::AccessFlagBits::eShaderWrite,
            vk::AccessFlagBits::eShaderRead,
            vk::PipelineStageFlagBits::eComputeShader,
            endDstStage);
        slot.initialized = true;
    }

    vk::ImageView view() const
    {
        if (slots_.empty())
            return {};
        return slots_[currentSlot_ % slots_.size()].finalView
            ? *slots_[currentSlot_ % slots_.size()].finalView
            : vk::ImageView{};
    }

    vk::Image image() const
    {
        if (slots_.empty())
            return {};
        return slots_[currentSlot_ % slots_.size()].finalImage
            ? *slots_[currentSlot_ % slots_.size()].finalImage
            : vk::Image{};
    }

private:
    void destroyResources()
    {
        slots_.clear();
        pool_ = {};
        resourcesReady_ = false;
        blocksX_ = 0;
        blocksY_ = 0;
        blockCount_ = 0;
        maskWords_ = 0;
        scale_ = 0;
        currentSlot_ = 0;
    }

    Runtime& runtime_;
    uint32_t tileSize_{};
    uint32_t frameRingSize_{1};
    uint32_t currentSlot_{};
    vk::Extent2D lowExtent_{};
    vk::Extent2D highExtent_{};
    uint32_t blocksX_{};
    uint32_t blocksY_{};
    uint32_t blockCount_{};
    uint32_t maskWords_{};
    uint32_t scale_{};
    vk::UniqueSampler sampler_;
    vk::UniqueDescriptorSetLayout coreLayout_;
    vk::UniquePipelineLayout corePipelineLayout_;
    vk::UniqueDescriptorSetLayout blurLayout_;
    vk::UniquePipelineLayout blurPipelineLayout_;
    vk::UniqueDescriptorSetLayout compositeLayout_;
    vk::UniquePipelineLayout compositePipelineLayout_;
    vk::UniqueDescriptorSetLayout compositeActiveLayout_;
    vk::UniquePipelineLayout compositeActivePipelineLayout_;
    vk::UniqueDescriptorPool pool_;
    vk::UniquePipeline corePipeline_;
    vk::UniquePipeline blurPipeline_;
    vk::UniquePipeline compositePipeline_;
    vk::UniquePipeline compositeActivePipeline_;
    std::vector<Slot> slots_;
    bool resourcesReady_{};
};
} // namespace

std::vector<float> frameGateStats(
    const std::vector<float>& scores,
    const std::vector<std::string>& names
) {
    const size_t count = scores.size();
    double sum = 0.0;
    double square = 0.0;
    float maximum = 0.0F;
    for (const float value : scores) {
        sum += value;
        square += static_cast<double>(value) * value;
        maximum = std::max(maximum, value);
    }
    const double mean = count ? sum / static_cast<double>(count) : 0.0;
    const double variance = count
        ? std::max(0.0, square / static_cast<double>(count) - mean * mean)
        : 0.0;
    const float stddev = static_cast<float>(std::sqrt(variance));
    std::vector<float> sorted = scores;
    std::sort(sorted.begin(), sorted.end());
    auto percentile = [&](double q) -> float {
        if (sorted.empty())
            return 0.0F;
        const size_t index = std::min(sorted.size() - 1,
            static_cast<size_t>(q * static_cast<double>(sorted.size() - 1)));
        return sorted[index];
    };
    const float p10 = percentile(0.10);
    const float p50 = percentile(0.50);
    const float p90 = percentile(0.90);
    std::vector<float> values;
    values.reserve(names.size());
    for (const auto& name : names) {
        if (name == "q0_mean") values.push_back(static_cast<float>(mean));
        else if (name == "q0_std") values.push_back(stddev);
        else if (name == "q0_p10") values.push_back(p10);
        else if (name == "q0_p50") values.push_back(p50);
        else if (name == "q0_p90") values.push_back(p90);
        else if (name == "q0_max") values.push_back(maximum);
        else values.push_back(0.0F);
    }
    return values;
}

struct HybridUpscaler::Impl {
    Runtime& runtime;
    HybridOptions options;
    vk::Extent2D inputExtent;
    vk::Extent2D outputExtent;
    bool supported{};
    bool gateAttempted{};
    bool useHybrid{};
    bool easuInPrepare{};
    std::string fallbackReason;

    EasuUpscaler easu;
    GateModel gateModel;
    FrameGateModel frameGate;
    bool frameGateEnabled{};
    GateSelector selector;
    std::unique_ptr<GateFeaturePass> gatePass;
    std::unique_ptr<NeuralTileRenderer> neural;
    MaskRenderer mask;
    std::vector<uint32_t> selected;
    std::vector<uint32_t> lastMoving;
    std::vector<uint64_t> activeUntilNs;
    std::vector<uint32_t> settledFrames;
    std::vector<uint64_t> fineActiveUntilNs;
    std::vector<uint32_t> fineSettledFrames;
    std::vector<uint8_t> fineEligible;
    std::deque<std::vector<float>> motionHistory;
    std::vector<uint8_t> previousFineSelected;
    std::vector<float> fineMotion;
    std::vector<float> features;
    bool debugFallback{};
    bool maskOutput{};
    bool asyncPrepareGate{};
    bool deferredGateEnabled{};
    bool deferredPending{};
    uint64_t deferredPendingTimestampNs{};
    uint64_t currentTimestampNs{};
    bool deferredGateConsumed{};
    bool deferredGateWillRecord{};
    bool deferredRecordGate{};
    uint32_t frameRingSize{1};
    uint32_t nextSlot{};
    uint32_t currentSlot{};
    vk::Queue prepareQueue{};
    std::ofstream debugCsv;
    std::ofstream debugMotionCsv;
    std::ofstream debugFineCsv;
    uint64_t debugFrame{};
    std::chrono::steady_clock::time_point debugStart;
    uint32_t heavyPanRun{};
    float prevGlobalDx{};
    float prevGlobalDy{};
    uint32_t fineTilesX{};
    uint32_t fineTilesY{};
    uint32_t fineCount{};
    uint32_t motionTilesX{};
    uint32_t motionTilesY{};
    uint32_t gateTilesX{};
    uint32_t gateTilesY{};

    vk::UniqueCommandPool preparePool;
    vk::UniqueCommandBuffer prepareCommand;
    vk::UniqueFence prepareFence;

    Impl(
        Runtime& runtime_,
        vk::Extent2D input,
        vk::Extent2D output,
        HybridOptions options_
    )
        : runtime{runtime_},
          options{std::move(options_)},
          easu(runtime_, input, output, options.sharpening, options.sharpness,
                std::max<uint32_t>(1, options.frameRingSize)),
          mask(runtime_, options.tileSize,
                std::max<uint32_t>(1, options.frameRingSize))
    {
        frameRingSize = std::max<uint32_t>(1, options.frameRingSize);
        debugStart = std::chrono::steady_clock::now();
        if (!options.debugCsvPath.empty()) {
            debugCsv.open(options.debugCsvPath, std::ios::trunc);
            if (debugCsv) {
                debugCsv << "frame,time_s,prepare_ms,wait_ms,read_ms,"
                    "select_ms,global_dx,global_dy,global_speed,"
                    "heavy_pan_run,heavy_pan,mean_changed,max_changed,"
                    "mean_residual,max_residual,active_motion,eligible_motion,"
                    "active_fine,selected_fine,mean_flicker,max_flicker,"
                    "selected_flicker,selected_salience,fallback,reason\n";
            }
        }
        if (!options.debugMotionCsvPath.empty()) {
            debugMotionCsv.open(options.debugMotionCsvPath, std::ios::trunc);
            if (debugMotionCsv) {
                debugMotionCsv << "frame,tile,tx,ty,mean_abs,changed,dx,dy,"
                    "residual\n";
            }
        }
        if (!options.debugFineCsvPath.empty()) {
            debugFineCsv.open(options.debugFineCsvPath, std::ios::trunc);
            if (debugFineCsv) {
                debugFineCsv << "frame,tile,tx,ty,salience,flicker_max,"
                    "flicker_mean,eligible,selected,motion_raw,"
                    "motion_blur,motion_c2,motion_c4,motion_max_raw,"
                    "motion_max_blur\n";
            }
        }
        std::string error;
        gateModel = loadGateModel(options.gatePath, error);
        if (!gateModel.valid)
            throw std::runtime_error(error);
        std::filesystem::path modelPath(options.modelPath);
        std::error_code ec;
        if (std::filesystem::is_directory(modelPath, ec))
            modelPath /= "model.ofg";
        neural = std::make_unique<NeuralTileRenderer>(
            runtime, modelPath.string(), frameRingSize);
        if (gateModel.outputScale != neural->scale())
            throw std::runtime_error(
                "gate model scale " + std::to_string(gateModel.outputScale) +
                " does not match neural model scale " +
                std::to_string(neural->scale()));
        GateSelectorConfig selectorConfig = options.selector;
        if (gateModel.hasMinScore)
            selectorConfig.minScore = gateModel.minScore;
        if (options.gateMinScoreOverride)
            selectorConfig.minScore = *options.gateMinScoreOverride;
        selector = GateSelector(selectorConfig);
        if (!options.frameGatePath.empty()) {
            frameGate = loadFrameGateModel(options.frameGatePath, error);
            if (!frameGate.valid)
                throw std::runtime_error(error);
            const std::array<const char*, 6> supported = {
                "q0_mean", "q0_std", "q0_p10", "q0_p50", "q0_p90", "q0_max"
            };
            for (const auto& name : frameGate.featureNames) {
                if (std::find_if(supported.begin(), supported.end(),
                        [&](const char* item) { return name == item; }) ==
                    supported.end())
                    throw std::runtime_error(
                        "unsupported frame gate feature " + name);
            }
            if (options.frameGateThreshold &&
                (!std::isfinite(*options.frameGateThreshold) ||
                 *options.frameGateThreshold < 0.0F ||
                 *options.frameGateThreshold > 1.0F))
                throw std::runtime_error(
                    "frame gate threshold must be 0..1");
            frameGateEnabled = true;
        }
        gatePass = std::make_unique<GateFeaturePass>(
            runtime, input.width, input.height, 128, options.tileSize,
            neural->scale());
        const bool motionEnabled = options.selector.motionMin > 0.0F;
        asyncPrepareGate = runtime.asyncCompute && options.asyncPrepare &&
            motionEnabled && !frameGateEnabled && !gateModel.hasOod;
        deferredGateEnabled = options.deferredGate && motionEnabled &&
            !frameGateEnabled && !gateModel.hasOod;
        prepareQueue = asyncPrepareGate
            ? runtime.computeQueue : runtime.queue;
        const uint32_t prepareQueueFamily = asyncPrepareGate
            ? runtime.computeQueueFamily : runtime.queueFamily;
        preparePool = vkutil::createCommandPool(
            runtime.dld, *runtime.device, prepareQueueFamily, true);
        prepareCommand = vkutil::createCommandBuffer(
            runtime.dld, *runtime.device, *preparePool);
        prepareFence = vkutil::createFence(runtime.dld, *runtime.device);
        resize(input, output);
    }

    void resize(vk::Extent2D input, vk::Extent2D output)
    {
        if (input == inputExtent && output == outputExtent)
            return;
        runtime.device->waitIdle(runtime.dld);
        easu.resize(input, output);
        inputExtent = input;
        outputExtent = output;
        if (input.width != 0 && input.height != 0)
            gatePass->resize(input.width, input.height, 128, options.tileSize,
                neural->scale());
        const uint32_t modelScale = neural->scale();
        supported = input.width != 0 && input.height != 0 &&
            output.width == input.width * modelScale &&
            output.height == input.height * modelScale;
        if (supported) {
            neural->resize(input, output, options.tileSize);
            mask.resize(input, output, modelScale);
            fineTilesX = (input.width + options.tileSize - 1) / options.tileSize;
            fineTilesY = (input.height + options.tileSize - 1) / options.tileSize;
            fineCount = fineTilesX * fineTilesY;
            motionTilesX = (input.width + 63) / 64;
            motionTilesY = (input.height + 63) / 64;
            gateTilesX = (input.width + 127) / 128;
            gateTilesY = (input.height + 127) / 128;
        }
        selector.reset();
        selected.clear();
        lastMoving.clear();
        activeUntilNs.clear();
        settledFrames.clear();
        fineActiveUntilNs.clear();
        fineSettledFrames.clear();
        fineEligible.clear();
        motionHistory.clear();
        previousFineSelected.clear();
        heavyPanRun = 0;
        prevGlobalDx = 0.0F;
        prevGlobalDy = 0.0F;
        gateAttempted = false;
        useHybrid = false;
        debugFallback = false;
        deferredPending = false;
        deferredPendingTimestampNs = 0;
        deferredGateConsumed = false;
        deferredGateWillRecord = false;
        deferredRecordGate = false;
        nextSlot = 0;
        currentSlot = 0;
    }

    bool prepareDeferred(const Frame& frame, std::string& error)
    {
        gateAttempted = false;
        debugFallback = false;
        easuInPrepare = false;
        if (!supported) {
            selected.clear();
            lastMoving.clear();
            useHybrid = false;
            fallbackReason = "unsupported output scale or tile count";
            return true;
        }
        if (frame.extent != inputExtent) {
            error = "hybrid input extent changed";
            return false;
        }
        if (!isSdrFormat(frame.format)) {
            useHybrid = false;
            fallbackReason = "unsupported frame format (SDR required)";
            return true;
        }
        const uint64_t nowNs = frame.timestampNs != 0
            ? frame.timestampNs
            : static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
        currentTimestampNs = nowNs;
        if (frame.gateComplete) {
            deferredGateConsumed = true;
            if (deferredPending) {
                const auto start = std::chrono::steady_clock::now();
                const auto rejectFeatureStage =
                    [](std::string& failure) -> bool {
                        failure =
                            "deferred gate feature stage is unsupported";
                        return false;
                    };
                gateAttempted = true;
                selected.clear();
                lastMoving.clear();
                useHybrid = false;
                fallbackReason.clear();
                evaluateGateResults(
                    deferredPendingTimestampNs, start, 0.0, 0.0,
                    rejectFeatureStage);
                deferredPending = false;
                deferredPendingTimestampNs = 0;
            }
        }
        if (!selected.empty())
            fallbackReason.clear();
        else if (fallbackReason.empty())
            fallbackReason = deferredPending
                ? "gate selection pending" : "no gate result yet";
        useHybrid = !selected.empty();
        if (!deferredPending && frame.recordGate) {
            deferredGateWillRecord = true;
            deferredRecordGate = true;
        }
        return true;
    }

    bool prepare(Runtime&, const Frame& frame, std::string& error)
    {
        currentSlot = nextSlot;
        nextSlot = (nextSlot + 1U) % frameRingSize;
        deferredGateConsumed = false;
        deferredGateWillRecord = false;
        deferredRecordGate = false;
        if (deferredGateEnabled)
            return prepareDeferred(frame, error);
        gateAttempted = false;
        useHybrid = false;
        debugFallback = false;
        easuInPrepare = false;
        selected.clear();
        lastMoving.clear();
        fallbackReason.clear();
        if (!supported) {
            fallbackReason = "unsupported output scale or tile count";
            return true;
        }
        if (frame.extent != inputExtent) {
            error = "hybrid input extent changed";
            return false;
        }
        if (!isSdrFormat(frame.format)) {
            fallbackReason = "unsupported frame format (SDR required)";
            return true;
        }
        const uint64_t nowNs = frame.timestampNs != 0
            ? frame.timestampNs
            : static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
        const auto prepareStartTime = std::chrono::steady_clock::now();
        double waitMs = 0.0;
        double readMs = 0.0;
        const bool motionEnabled = options.selector.motionMin > 0.0F;

        vk::Semaphore pendingGateSemaphore = frame.gateSemaphore;
        uint64_t pendingGateValue = frame.gateValue;
        const auto submitAndWait = [&](std::string& failure) -> bool {
            prepareCommand->end(runtime.dld);
            const auto submitTime = std::chrono::steady_clock::now();
            runtime.device->resetFences(*prepareFence, runtime.dld);
            vk::TimelineSemaphoreSubmitInfo timelineInfo{};
            vk::SubmitInfo submitInfo{
                .commandBufferCount = 1,
                .pCommandBuffers = &*prepareCommand
            };
            const vk::PipelineStageFlags waitStage =
                vk::PipelineStageFlagBits::eAllCommands;
            uint64_t waitValue = pendingGateValue;
            if (pendingGateSemaphore) {
                timelineInfo.waitSemaphoreValueCount = 1;
                timelineInfo.pWaitSemaphoreValues = &waitValue;
                submitInfo.pNext = &timelineInfo;
                submitInfo.waitSemaphoreCount = 1;
                submitInfo.pWaitSemaphores = &pendingGateSemaphore;
                submitInfo.pWaitDstStageMask = &waitStage;
            }
            prepareQueue.submit(submitInfo, *prepareFence, runtime.dld);
            if (pendingGateSemaphore) {
                pendingGateSemaphore = {};
                pendingGateValue = 0;
            }
            if (runtime.device->waitForFences(
                    *prepareFence, true, UINT64_MAX, runtime.dld) !=
                vk::Result::eSuccess) {
                failure = "gate fence wait failed";
                return false;
            }
            waitMs += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - submitTime).count();
            return true;
        };

        std::string gateError;
        prepareCommand->reset({}, runtime.dld);
        prepareCommand->begin(
            { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
            runtime.dld);
        // The motion/DCT gate stage samples only the low-resolution frame.
        // Render EASU in the main present command for that path so it does
        // not sit on the synchronous prepare critical path.
        easuInPrepare = !motionEnabled || frameGateEnabled ||
            gateModel.hasOod;
        if (easuInPrepare) {
            easu.recordSlot(
                *prepareCommand, frame.view, frame.extent, currentSlot);
            memoryBarrier(runtime, *prepareCommand,
                vk::AccessFlagBits::eShaderWrite,
                vk::AccessFlagBits::eShaderRead);
        }
        const GateFeatureInputs inputs{
            .low = frame.view,
            .easu = easu.view(),
            .swapRedBlue = false
        };
        const bool flickerComputed = options.flickerWeight > 0.0F ||
            static_cast<bool>(debugCsv) || static_cast<bool>(debugFineCsv);
        bool gateRecorded = false;
        if (motionEnabled) {
            gateRecorded = gatePass->recordMotionStage(
                *prepareCommand, inputs, gateError, flickerComputed);
        } else {
            gateRecorded = gatePass->record(
                *prepareCommand, inputs, gateError);
        }
        std::string submitFailure;
        if (!submitAndWait(submitFailure)) {
            fallbackReason = submitFailure;
            return true;
        }
        gateAttempted = true;
        if (!gateRecorded) {
            fallbackReason = gateError.empty()
                ? "gate feature pass failed" : gateError;
            return true;
        }

        return evaluateGateResults(nowNs, prepareStartTime, waitMs, readMs, submitAndWait);
    }

    bool evaluateGateResults(
        uint64_t nowNs,
        std::chrono::steady_clock::time_point prepareStartTime,
        double waitMs,
        double readMs,
        const std::function<bool(std::string&)>& submitAndWait
    ) {
        const bool motionEnabled = options.selector.motionMin > 0.0F;
        const uint32_t tiles = gatePass->tileCount();
        const uint32_t motionCount = gatePass->motionTileCount();
        std::string submitFailure;
        const bool flickerComputed = options.flickerWeight > 0.0F ||
            static_cast<bool>(debugCsv) || static_cast<bool>(debugFineCsv);
        bool gateRecorded = false;
        std::string gateError;
        std::string readError;
        const auto readTimed = [&](auto&& reader, std::vector<float>& out) {
            const auto start = std::chrono::steady_clock::now();
            const bool ok = reader(out, readError);
            readMs += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
            return ok;
        };

        std::vector<float> scores(tiles, 0.0F);
        const auto scoreAndCheckGates = [&]() -> bool {
            for (uint32_t i = 0; i < tiles; ++i) {
                scores[i] = gateModel.score(
                    &features[static_cast<size_t>(i) * 31]);
                if (!std::isfinite(scores[i])) {
                    fallbackReason = "non-finite gate score";
                    return false;
                }
            }
            if (gateModel.hasOod) {
                std::vector<float> distances(tiles);
                for (uint32_t i = 0; i < tiles; ++i) {
                    distances[i] = gateModel.oodDistance(
                        &features[static_cast<size_t>(i) * 31]);
                    if (!std::isfinite(distances[i])) {
                        fallbackReason = "non-finite gate OOD distance";
                        return false;
                    }
                }
                const size_t middle = distances.size() / 2;
                std::nth_element(distances.begin(),
                    distances.begin() + static_cast<std::ptrdiff_t>(middle),
                    distances.end());
                const float median = distances[middle];
                if (median > gateModel.oodFrameThreshold) {
                    fallbackReason = "gate OOD abstained";
                    selector.reset();
                    return false;
                }
            }
            if (frameGateEnabled) {
                const std::vector<float> stats =
                    frameGateStats(scores, frameGate.featureNames);
                const float probability = frameGate.score(stats);
                const float threshold = options.frameGateThreshold.value_or(
                    frameGate.threshold);
                if (!std::isfinite(probability) || probability < threshold) {
                    fallbackReason = "frame gate abstained";
                    selector.reset();
                    return false;
                }
            }
            return true;
        };

        if (!motionEnabled) {
            if (!readTimed([&](std::vector<float>& out, std::string& err) {
                    return gatePass->read(out, err);
                }, features)) {
                fallbackReason = readError;
                return true;
            }
            if (features.size() < static_cast<size_t>(tiles) * 31) {
                fallbackReason = "gate feature buffer is short";
                return true;
            }
            if (!scoreAndCheckGates())
                return true;
            selected = selector.select(scores, false, nullptr);
            useHybrid = !selected.empty();
            if (!useHybrid)
                fallbackReason = "gate selected no tiles";
            return true;
        }

        std::vector<float> motion;
        if (!readTimed([&](std::vector<float>& out, std::string& err) {
                return gatePass->readMotion(out, err);
            }, motion)) {
            fallbackReason = readError;
            return true;
        }
        if (motion.size() < static_cast<size_t>(motionCount) * 6) {
            fallbackReason = "gate motion buffer is short";
            return true;
        }
        if (debugMotionCsv) {
            for (uint32_t i = 0; i < motionCount; ++i) {
                const size_t base = static_cast<size_t>(i) * 6;
                const uint32_t tx = i % motionTilesX;
                const uint32_t ty = i / motionTilesX;
                debugMotionCsv << debugFrame << ',' << i << ',' << tx << ','
                    << ty << ',' << motion[base + 0] << ','
                    << motion[base + 1] << ',' << motion[base + 2] << ','
                    << motion[base + 3] << ',' << motion[base + 4] << '\n';
            }
        }

        if (activeUntilNs.size() != motionCount) {
            activeUntilNs.assign(motionCount, 0);
            settledFrames.assign(motionCount, 0);
        }
        if (previousFineSelected.size() != fineCount)
            previousFineSelected.assign(fineCount, 0);
        const uint64_t activityNs = static_cast<uint64_t>(
            std::max(0.0F, options.activityMs) * 1.0e6F);
        std::vector<float> motionFrac(motionCount, 0.0F);
        std::vector<float> motionResidual(motionCount, 0.0F);
        std::vector<float> flowX;
        std::vector<float> flowY;
        flowX.reserve(motionCount);
        flowY.reserve(motionCount);
        for (uint32_t i = 0; i < motionCount; ++i) {
            const size_t base = static_cast<size_t>(i) * 6;
            motionFrac[i] = motion[base + 1];
            motionResidual[i] = motion[base + 4];
            if (motionFrac[i] >= options.selector.motionMin) {
                flowX.push_back(motion[base + 2]);
                flowY.push_back(motion[base + 3]);
            }
        }
        const auto medianOf = [](std::vector<float>& values) {
            if (values.empty())
                return 0.0F;
            const size_t mid = values.size() / 2;
            std::nth_element(values.begin(),
                values.begin() + static_cast<std::ptrdiff_t>(mid),
                values.end());
            return values[mid];
        };
        const float globalDx = medianOf(flowX);
        const float globalDy = medianOf(flowY);
        const float globalSpeed = std::hypot(globalDx, globalDy);
        if (globalSpeed >= options.heavyPanSpeed) {
            if (heavyPanRun > 0) {
                const float prevSpeed = std::hypot(prevGlobalDx, prevGlobalDy);
                const float dot = globalDx * prevGlobalDx +
                    globalDy * prevGlobalDy;
                if (prevSpeed <= 1e-6F ||
                    dot < 0.25F * globalSpeed * prevSpeed) {
                    heavyPanRun = 0;
                }
            }
            heavyPanRun++;
        } else {
            heavyPanRun = 0;
        }
        prevGlobalDx = globalDx;
        prevGlobalDy = globalDy;
        const bool globalHeavyPan = options.heavyPanFrames == 0
            ? globalSpeed >= options.heavyPanSpeed
            : heavyPanRun >= options.heavyPanFrames;
        if (globalHeavyPan) {
            std::fill(previousFineSelected.begin(),
                previousFineSelected.end(), 0U);
            motionHistory.clear();
        }

        std::vector<uint8_t> eligibleMotion(motionCount, 0U);
        std::vector<uint8_t> activeMotion(motionCount, 0U);
        for (uint32_t m = 0; m < motionCount; ++m) {
            const bool moving = motionFrac[m] >= options.selector.motionMin;
            if (moving)
                activeUntilNs[m] = nowNs + activityNs;
            const bool active = activeUntilNs[m] > nowNs;
            if (globalHeavyPan) {
                settledFrames[m] = 0;
            } else if (active && settledFrames[m] < 255) {
                settledFrames[m]++;
            }
            eligibleMotion[m] = (!globalHeavyPan && active &&
                settledFrames[m] >= options.settleFrames) ? 1U : 0U;
            activeMotion[m] = (moving || active) ? 1U : 0U;
        }
        uint32_t eligibleMotionCount = 0;
        for (uint32_t m = 0; m < motionCount; ++m) {
            if (eligibleMotion[m])
                eligibleMotionCount++;
        }
        for (uint32_t fy = 0; fy < fineTilesY; ++fy) {
            for (uint32_t fx = 0; fx < fineTilesX; ++fx) {
                const uint32_t ft = fy * fineTilesX + fx;
                if (ft >= fineCount)
                    continue;
                const uint32_t centerX = fx * options.tileSize +
                    options.tileSize / 2;
                const uint32_t centerY = fy * options.tileSize +
                    options.tileSize / 2;
                const uint32_t mx = std::min(motionTilesX - 1, centerX / 64);
                const uint32_t my = std::min(motionTilesY - 1, centerY / 64);
                if (!motionEnabled &&
                    activeMotion[my * motionTilesX + mx])
                    lastMoving.push_back(ft);
            }
        }

        std::vector<float> fine;
        std::vector<float> flicker;
        double debugFlickerMaxSum = 0.0;
        float debugFlickerMax = 0.0F;
        double debugSelectedFlicker = 0.0;
        double debugSelectedSalience = 0.0;
        const auto selectStartTime = std::chrono::steady_clock::now();
        const auto writeDebugRow = [&](bool fallback) {
            const uint64_t rowFrame = debugFrame++;
            if (!debugCsv)
                return;
            double changedSum = 0.0;
            float changedMax = 0.0F;
            double residualSum = 0.0;
            float residualMax = 0.0F;
            uint32_t activeMotionCount = 0;
            uint32_t eligibleCount = 0;
            for (uint32_t m = 0; m < motionCount; ++m) {
                changedSum += motionFrac[m];
                changedMax = std::max(changedMax, motionFrac[m]);
                residualSum += motionResidual[m];
                residualMax = std::max(residualMax, motionResidual[m]);
                activeMotionCount += activeMotion[m];
                eligibleCount += eligibleMotion[m];
            }
            const auto nowTime = std::chrono::steady_clock::now();
            const double seconds = std::chrono::duration<double>(
                nowTime - debugStart).count();
            const double prepareMs = std::chrono::duration<double, std::milli>(
                nowTime - prepareStartTime).count();
            const double selectMs = std::chrono::duration<double, std::milli>(
                nowTime - selectStartTime).count();
            const double inv = motionCount > 0 ? 1.0 / motionCount : 0.0;
            debugCsv << rowFrame << ',' << seconds << ',' << prepareMs << ','
                << waitMs << ',' << readMs << ',' << selectMs << ','
                << globalDx << ',' << globalDy << ',' << globalSpeed << ','
                << heavyPanRun << ',' << (globalHeavyPan ? 1 : 0) << ','
                << (changedSum * inv) << ',' << changedMax << ','
                << (residualSum * inv) << ',' << residualMax << ','
                << activeMotionCount << ',' << eligibleCount << ','
                << lastMoving.size() << ',' << selected.size() << ','
                << (fineCount > 0 ? debugFlickerMaxSum / fineCount : 0.0)
                << ',' << debugFlickerMax << ','
                << debugSelectedFlicker << ',' << debugSelectedSalience << ','
                << (fallback ? 1 : 0) << ',' << fallbackReason << '\n';
            debugCsv.flush();
        };

        if (!motionEnabled && eligibleMotionCount == 0) {
            selected.clear();
            useHybrid = false;
            fallbackReason = globalHeavyPan
                ? "heavy pan fallback" : "no settled active tiles";
            writeDebugRow(true);
            return true;
        }

        if (!readTimed([&](std::vector<float>& out, std::string& err) {
                return gatePass->readFine(out, err);
            }, fine)) {
            fallbackReason = readError;
            writeDebugRow(true);
            return true;
        }
        if (fine.size() < fineCount) {
            fallbackReason = "gate fine buffer is short";
            writeDebugRow(true);
            return true;
        }
        std::fill(fineMotion.begin(), fineMotion.end(), 0.0F);
        if (motionEnabled) {
            std::vector<float> fineMotionRaw;
            if (!readTimed([&](std::vector<float>& out, std::string& err) {
                    return gatePass->readFineMotion(out, err);
                }, fineMotionRaw)) {
                fallbackReason = readError;
                writeDebugRow(true);
                return true;
            }
            if (fineMotionRaw.size() < static_cast<size_t>(fineCount) * 6) {
                fallbackReason = "gate fine motion buffer is short";
                writeDebugRow(true);
                return true;
            }
            fineMotion.assign(fineMotionRaw.begin(),
                fineMotionRaw.begin() + fineCount * 6);
        }
        std::vector<float> fineMotionStrength(fineCount, 0.0F);
        float fineMotionMedian = 0.0002F;
        if (motionEnabled) {
            if (fineActiveUntilNs.size() != fineCount) {
                fineActiveUntilNs.assign(fineCount, 0);
                fineSettledFrames.assign(fineCount, 0);
            }
            std::vector<float> rawStrength(fineCount, 0.0F);
            for (uint32_t ft = 0; ft < fineCount; ++ft) {
                const size_t base = static_cast<size_t>(ft) * 6;
                const float blur = fineMotion[base + 1];
                const float maxBlur = fineMotion[base + 5];
                rawStrength[ft] = (std::isfinite(blur) &&
                    std::isfinite(maxBlur))
                    ? std::max(0.0F, blur + 0.05F * maxBlur) : 0.0F;
            }
            const size_t motionWindow = 3;
            motionHistory.push_back(rawStrength);
            while (motionHistory.size() > motionWindow)
                motionHistory.pop_front();
            for (const auto& frame : motionHistory) {
                for (uint32_t ft = 0; ft < fineCount; ++ft)
                    fineMotionStrength[ft] += frame[ft];
            }
            const float invHistory =
                1.0F / static_cast<float>(motionHistory.size());
            for (float& value : fineMotionStrength)
                value *= invHistory;
            std::vector<float> sortedStrength = fineMotionStrength;
            std::nth_element(sortedStrength.begin(),
                sortedStrength.begin() + static_cast<std::ptrdiff_t>(
                    fineCount / 2),
                sortedStrength.end());
            const float noiseFloor = sortedStrength[fineCount / 2];
            fineMotionMedian = std::isfinite(noiseFloor)
                ? std::max(noiseFloor, 0.0002F) : 0.0002F;
            const float noiseThreshold = std::isfinite(noiseFloor)
                ? noiseFloor * 1.5F : 0.0005F;
            const float motionThreshold = std::min(0.0020F,
                std::max(0.0004F, noiseThreshold));
            fineEligible.assign(fineCount, 0U);
            lastMoving.clear();
            for (uint32_t ft = 0; ft < fineCount; ++ft) {
                const bool movingFine =
                    fineMotionStrength[ft] >= motionThreshold;
                if (movingFine)
                    fineActiveUntilNs[ft] = nowNs + activityNs;
                const bool active = fineActiveUntilNs[ft] > nowNs;
                if (globalHeavyPan) {
                    fineSettledFrames[ft] = 0;
                } else if (active && fineSettledFrames[ft] < 255) {
                    fineSettledFrames[ft]++;
                }
                fineEligible[ft] = (!globalHeavyPan && active &&
                    fineSettledFrames[ft] >= options.settleFrames) ? 1U : 0U;
                if (active)
                    lastMoving.push_back(ft);
            }
            uint32_t fineEligibleCount = 0;
            for (uint32_t ft = 0; ft < fineCount; ++ft)
                fineEligibleCount += fineEligible[ft];
            if (fineEligibleCount == 0) {
                selected.clear();
                useHybrid = false;
                fallbackReason = globalHeavyPan
                    ? "heavy pan fallback" : "no settled active tiles";
                std::fill(previousFineSelected.begin(),
                    previousFineSelected.end(), 0U);
                motionHistory.clear();
                writeDebugRow(true);
                return true;
            }
        }
        if (flickerComputed) {
            if (!readTimed([&](std::vector<float>& out, std::string& err) {
                    return gatePass->readFlicker(out, err);
                }, flicker)) {
                fallbackReason = readError;
                writeDebugRow(true);
                return true;
            }
            if (flicker.size() < static_cast<size_t>(fineCount) * 2) {
                fallbackReason = "gate flicker buffer is short";
                writeDebugRow(true);
                return true;
            }
            for (uint32_t ft = 0; ft < fineCount; ++ft) {
                const float peak = flicker[static_cast<size_t>(ft) * 2];
                if (std::isfinite(peak)) {
                    debugFlickerMaxSum += peak;
                    debugFlickerMax = std::max(debugFlickerMax, peak);
                }
            }
        }
        if (frameGateEnabled || gateModel.hasOod) {
            prepareCommand->reset({}, runtime.dld);
            prepareCommand->begin(
                { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
                runtime.dld);
            gateRecorded = gatePass->recordFeatureStage(
                *prepareCommand, gateError);
            if (!submitAndWait(submitFailure)) {
                fallbackReason = submitFailure;
                writeDebugRow(true);
                return true;
            }
            if (!gateRecorded) {
                fallbackReason = gateError.empty()
                    ? "gate feature pass failed" : gateError;
                writeDebugRow(true);
                return true;
            }
            if (!readTimed([&](std::vector<float>& out, std::string& err) {
                    return gatePass->read(out, err);
                }, features)) {
                fallbackReason = readError;
                writeDebugRow(true);
                return true;
            }
            if (features.size() < static_cast<size_t>(tiles) * 31) {
                fallbackReason = "gate feature buffer is short";
                writeDebugRow(true);
                return true;
            }
            if (!scoreAndCheckGates()) {
                selected.clear();
                useHybrid = false;
                writeDebugRow(true);
                return true;
            }
        }

        struct FineCandidate {
            uint32_t index;
            float value;
        };
        std::vector<FineCandidate> candidates;
        candidates.reserve(fineCount);
        std::vector<float> tileRank(fineCount, 0.0F);
        std::vector<uint8_t> seedValid(fineCount, 0U);
        size_t seedCount = 0;
        for (uint32_t fy = 0; fy < fineTilesY; ++fy) {
            for (uint32_t fx = 0; fx < fineTilesX; ++fx) {
                const uint32_t ft = fy * fineTilesX + fx;
                if (ft >= fineCount)
                    continue;
                const uint32_t centerX = fx * options.tileSize +
                    options.tileSize / 2;
                const uint32_t centerY = fy * options.tileSize +
                    options.tileSize / 2;
                const uint32_t mx = std::min(motionTilesX - 1, centerX / 64);
                const uint32_t my = std::min(motionTilesY - 1, centerY / 64);
                const uint32_t m = my * motionTilesX + mx;
                const bool seed = motionEnabled
                    ? fineEligible[ft] != 0 : eligibleMotion[m] != 0;
                if (!motionEnabled && !seed)
                    continue;
                const float salience = fine[ft];
                if (!std::isfinite(salience))
                    continue;
                if (!motionEnabled && !(salience > 0.0F))
                    continue;
                float value = std::max(0.0F, salience) + 1e-6F;
                if (options.flickerWeight > 0.0F && flickerComputed) {
                    const float flickerPeak =
                        flicker[static_cast<size_t>(ft) * 2];
                    // GravityMark calibration: normal moving render detail
                    // stays below ~0.95 relative HF change; near-complete
                    // flicker approaches 0.965-0.97. Only penalise the
                    // deadzone above 0.96 so real motion is left untouched.
                    constexpr float kFlickerThreshold = 0.96F;
                    if (std::isfinite(flickerPeak) &&
                        flickerPeak > kFlickerThreshold) {
                        const float excess = std::min(1.0F,
                            (flickerPeak - kFlickerThreshold) / 0.04F);
                        const float suppress = std::max(0.02F,
                            1.0F - options.flickerWeight * excess);
                        value *= suppress;
                    }
                }
                if (motionEnabled) {
                    const float relativeMotion = std::min(8.0F,
                        fineMotionStrength[ft] /
                            std::max(fineMotionMedian, 1.0e-5F));
                    value *= 1.0F + 0.30F * (relativeMotion - 1.0F);
                }
                if (previousFineSelected[ft] != 0)
                    value *= motionEnabled ? 6.0F : 1.15F;
                if (!motionEnabled)
                    value *= 1.0F +
                        std::min(1.0F, motionResidual[m] * 8.0F);
                tileRank[ft] = value;
                if (seed) {
                    seedValid[ft] = 1U;
                    seedCount++;
                    if (motionEnabled)
                        candidates.push_back({ft, value});
                } else if (!motionEnabled) {
                    candidates.push_back({ft, value});
                }
            }
        }
        size_t wanted = static_cast<size_t>(std::llround(
            static_cast<double>(options.selector.budget) *
            static_cast<double>(motionEnabled ? seedCount
                                              : candidates.size())));
        const size_t areaCap = static_cast<size_t>(std::llround(
            static_cast<double>(options.maxNeuralArea) *
            static_cast<double>(fineCount)));
        wanted = std::min(wanted, areaCap);
        if (wanted > seedCount)
            wanted = seedCount;
        if (wanted > candidates.size())
            wanted = candidates.size();
        selected.clear();
        selected.reserve(wanted);
        if (motionEnabled && wanted > 0) {
            struct HeapItem {
                float score;
                uint32_t index;
            };
            struct HeapLess {
                bool operator()(const HeapItem& a, const HeapItem& b) const
                {
                    if (a.score != b.score)
                        return a.score < b.score;
                    return a.index > b.index;
                }
            };
            constexpr float kNeighbourBoost = 2.00F;
            std::priority_queue<HeapItem, std::vector<HeapItem>, HeapLess>
                heap;
            for (uint32_t ft = 0; ft < fineCount; ++ft) {
                if ((seedValid[ft] != 0 ||
                        previousFineSelected[ft] != 0) &&
                    tileRank[ft] > 0.0F)
                    heap.push({tileRank[ft], ft});
            }
            std::vector<float> neighbourCount(fineCount, 0.0F);
            std::vector<uint8_t> picked(fineCount, 0U);
            while (selected.size() < wanted && !heap.empty()) {
                const HeapItem top = heap.top();
                heap.pop();
                if (picked[top.index])
                    continue;
                const float current = tileRank[top.index] *
                    (1.0F + kNeighbourBoost * neighbourCount[top.index]);
                if (top.score + 1.0e-6F < current)
                    continue;
                picked[top.index] = 1U;
                selected.push_back(top.index);
                const uint32_t tx = top.index % fineTilesX;
                const uint32_t ty = top.index / fineTilesX;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0)
                            continue;
                        const int nxtX = int(tx) + dx;
                        const int nxtY = int(ty) + dy;
                        if (nxtX < 0 || nxtY < 0 ||
                            nxtX >= int(fineTilesX) ||
                            nxtY >= int(fineTilesY))
                            continue;
                        const uint32_t nxt =
                            uint32_t(nxtY) * fineTilesX + uint32_t(nxtX);
                        if (nxt >= fineCount || picked[nxt] ||
                            tileRank[nxt] <= 0.0F)
                            continue;
                        neighbourCount[nxt] += 1.0F;
                        heap.push({tileRank[nxt] *
                            (1.0F + kNeighbourBoost *
                                neighbourCount[nxt]), nxt});
                    }
                }
            }
        } else {
            std::sort(candidates.begin(), candidates.end(),
                [](const FineCandidate& a, const FineCandidate& b) {
                    if (a.value != b.value)
                        return a.value > b.value;
                    return a.index < b.index;
                });
            for (size_t i = 0; i < wanted; ++i)
                selected.push_back(candidates[i].index);
        }
        std::sort(selected.begin(), selected.end());
        std::fill(previousFineSelected.begin(),
            previousFineSelected.end(), 0U);
        for (const uint32_t ft : selected)
            previousFineSelected[ft] = 1U;
        useHybrid = !selected.empty();
        if (!useHybrid) {
            fallbackReason = globalHeavyPan
                ? "heavy pan fallback"
                : (candidates.empty() ? "no settled active tiles"
                                      : "no neural budget");
        }
        for (const uint32_t ft : selected) {
            if (flickerComputed)
                debugSelectedFlicker +=
                    flicker[static_cast<size_t>(ft) * 2];
            debugSelectedSalience += fine[ft];
        }
        if (debugFineCsv) {
            for (uint32_t fy = 0; fy < fineTilesY; ++fy) {
                for (uint32_t fx = 0; fx < fineTilesX; ++fx) {
                    const uint32_t ft = fy * fineTilesX + fx;
                    if (ft >= fineCount)
                        continue;
                    const uint32_t centerX = fx * options.tileSize +
                        options.tileSize / 2;
                    const uint32_t centerY = fy * options.tileSize +
                        options.tileSize / 2;
                    const uint32_t mx = std::min(motionTilesX - 1,
                        centerX / 64);
                    const uint32_t my = std::min(motionTilesY - 1,
                        centerY / 64);
                    const float flickerPeak = flickerComputed
                        ? flicker[static_cast<size_t>(ft) * 2] : 0.0F;
                    const float flickerMean = flickerComputed
                        ? flicker[static_cast<size_t>(ft) * 2 + 1] : 0.0F;
                    const size_t mb = static_cast<size_t>(ft) * 6;
                    const float motionRaw = fineMotion.size() > mb
                        ? fineMotion[mb] : 0.0F;
                    const float motionBlur = fineMotion.size() > mb + 1
                        ? fineMotion[mb + 1] : 0.0F;
                    const float motionC2 = fineMotion.size() > mb + 2
                        ? fineMotion[mb + 2] : 0.0F;
                    const float motionC4 = fineMotion.size() > mb + 3
                        ? fineMotion[mb + 3] : 0.0F;
                    const float motionMaxRaw = fineMotion.size() > mb + 4
                        ? fineMotion[mb + 4] : 0.0F;
                    const float motionMaxBlur = fineMotion.size() > mb + 5
                        ? fineMotion[mb + 5] : 0.0F;
                    debugFineCsv << debugFrame << ',' << ft << ',' << fx
                        << ',' << fy << ',' << fine[ft] << ','
                        << flickerPeak << ',' << flickerMean << ','
                        << static_cast<uint32_t>(
                            motionEnabled ? fineEligible[ft]
                                : eligibleMotion[my * motionTilesX + mx])
                        << ',' << static_cast<uint32_t>(
                            previousFineSelected[ft]) << ','
                        << motionRaw << ',' << motionBlur << ','
                        << motionC2 << ',' << motionC4 << ','
                        << motionMaxRaw << ',' << motionMaxBlur << '\n';
                }
            }
            debugFineCsv.flush();
        }
        writeDebugRow(!useHybrid);
        return true;
    }

    void record(
        vk::CommandBuffer command,
        vk::ImageView input,
        vk::Extent2D inputExtent_
    )
    {
        const uint32_t slot = currentSlot;
        maskOutput = false;
        if (!easuInPrepare) {
            easu.recordSlot(command, input, inputExtent_, slot);
            memoryBarrier(runtime, command,
                vk::AccessFlagBits::eShaderWrite,
                vk::AccessFlagBits::eShaderRead);
        }
        if (useHybrid) {
            std::string error;
            if (neural->record(command, input, inputExtent_, selected,
                    easu.view(), false, error, slot)) {
                mask.record(command, selected, easu.image(), easu.view(),
                    neural->view(), options.debugTiles, &lastMoving,
                    options.detailGain, options.neuralSharpen, slot);
                maskOutput = true;
            } else {
                fallbackReason = error;
                useHybrid = false;
                selected.clear();
            }
        }
        if (!maskOutput && options.debugTiles && gateAttempted) {
            mask.record(command, {}, easu.image(), easu.view(), easu.view(),
                true, &lastMoving, options.detailGain,
                options.neuralSharpen, slot);
            debugFallback = true;
            maskOutput = true;
        } else if (!maskOutput && supported && frameRingSize > 1U) {
            // Keep every frame's final image in the ring, including the
            // EASU fallback path, so no host wait on the previous composite
            // is needed.
            mask.record(command, {}, easu.image(), easu.view(), easu.view(),
                false, &lastMoving, options.detailGain,
                options.neuralSharpen, slot);
            maskOutput = true;
        }
        if (deferredGateEnabled && deferredRecordGate && !deferredPending) {
            const bool flickerComputed = options.flickerWeight > 0.0F ||
                static_cast<bool>(debugCsv) ||
                static_cast<bool>(debugFineCsv);
            const GateFeatureInputs gateInputs{
                .low = input,
                .easu = easu.view(),
                .swapRedBlue = false
            };
            std::string gateError;
            if (gatePass->recordMotionStage(
                    command, gateInputs, gateError, flickerComputed)) {
                deferredPending = true;
                deferredPendingTimestampNs = currentTimestampNs;
            } else {
                fallbackReason = gateError.empty()
                    ? "deferred gate pass failed" : gateError;
            }
            deferredRecordGate = false;
        }
    }

    vk::ImageView view() const
    {
        return (useHybrid || debugFallback || maskOutput)
            ? mask.view() : easu.view();
    }

    vk::Image image() const
    {
        return (useHybrid || debugFallback || maskOutput)
            ? mask.image() : easu.image();
    }
};

HybridUpscaler::HybridUpscaler(
    Runtime& runtime,
    vk::Extent2D input,
    vk::Extent2D output,
    HybridOptions options
)
    : impl_{std::make_unique<Impl>(runtime, input, output, std::move(options))}
{
}

HybridUpscaler::~HybridUpscaler() = default;

void HybridUpscaler::resize(vk::Extent2D input, vk::Extent2D output)
{
    impl_->resize(input, output);
}

bool HybridUpscaler::prepare(
    Runtime& runtime,
    const Frame& frame,
    std::string& error
)
{
    return impl_->prepare(runtime, frame, error);
}

void HybridUpscaler::record(
    vk::CommandBuffer command,
    vk::ImageView input,
    vk::Extent2D inputExtent
)
{
    impl_->record(command, input, inputExtent);
}

vk::ImageView HybridUpscaler::view() const
{
    return impl_->view();
}

vk::Image HybridUpscaler::image() const
{
    return impl_->image();
}

uint32_t HybridUpscaler::scale() const
{
    return impl_->neural->scale();
}

vk::Extent2D HybridUpscaler::outputExtent() const
{
    return impl_->outputExtent;
}

bool HybridUpscaler::hybridActive() const
{
    return impl_->useHybrid;
}

bool HybridUpscaler::asyncPrepare() const
{
    return impl_->asyncPrepareGate;
}

uint32_t HybridUpscaler::selectedTiles() const
{
    return static_cast<uint32_t>(impl_->selected.size());
}

uint32_t HybridUpscaler::movingTiles() const
{
    return static_cast<uint32_t>(impl_->lastMoving.size());
}

bool HybridUpscaler::lastSceneCut() const
{
    return impl_->selector.lastSceneCut();
}

uint32_t HybridUpscaler::tileCount() const
{
    return impl_->fineCount;
}

const char* HybridUpscaler::fallbackReason() const
{
    return impl_->fallbackReason.c_str();
}

uint32_t HybridUpscaler::frameRingSize() const
{
    return impl_->frameRingSize;
}

uint32_t HybridUpscaler::nextFrameSlot() const
{
    return impl_->nextSlot;
}

uint32_t HybridUpscaler::currentFrameSlot() const
{
    return impl_->currentSlot;
}

bool HybridUpscaler::deferredGate() const
{
    return impl_->deferredGateEnabled;
}

bool HybridUpscaler::gateConsumed() const
{
    return impl_->deferredGateConsumed;
}

bool HybridUpscaler::gateWillRecord() const
{
    return impl_->deferredGateWillRecord;
}

} // namespace openfg::scaler
