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
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace openfg::scaler {
namespace {

constexpr uint32_t kMaskTiles = 512;

bool isSdrFormat(vk::Format format)
{
    return format == vk::Format::eR8G8B8A8Unorm ||
        format == vk::Format::eB8G8R8A8Unorm;
}

struct MaskPush {
    uint32_t width;
    uint32_t height;
    uint32_t tileSize;
    uint32_t tilesX;
    uint32_t mask[16];
};

struct CompositePush {
    uint32_t highWidth;
    uint32_t highHeight;
    uint32_t lowWidth;
    uint32_t lowHeight;
    uint32_t tileSize;
    uint32_t tilesX;
    uint32_t mask[16];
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
    MaskRenderer(Runtime& runtime, uint32_t tileSize)
        : runtime_{runtime}, tileSize_{tileSize}
    {
        sampler_ = vkutil::createSampler(
            runtime_.dld, *runtime_.device,
            vk::SamplerAddressMode::eClampToEdge,
            vk::CompareOp::eNever, false);
        auto core = vkutil::createLayout(
            runtime_.dld, *runtime_.device,
            { storageBinding(0) }, sizeof(MaskPush));
        coreLayout_ = std::move(core.first);
        corePipelineLayout_ = std::move(core.second);
        auto blur = vkutil::createLayout(
            runtime_.dld, *runtime_.device,
            { storageBinding(0), storageBinding(1) }, sizeof(MaskPush));
        blurLayout_ = std::move(blur.first);
        blurPipelineLayout_ = std::move(blur.second);
        const std::array<vk::DescriptorSetLayoutBinding, 4> compositeBindings{{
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

                .stageFlags = vk::ShaderStageFlagBits::eCompute }
        }};
        auto composite = vkutil::createLayout(
            runtime_.dld, *runtime_.device,
            { compositeBindings.begin(), compositeBindings.end() },
            sizeof(CompositePush));
        compositeLayout_ = std::move(composite.first);
        compositePipelineLayout_ = std::move(composite.second);

        corePipeline_ = makePipeline(
            runtime_, *corePipelineLayout_, "hybrid_mask_core");
        blurPipeline_ = makePipeline(
            runtime_, *blurPipelineLayout_, "hybrid_mask_blur");
        compositePipeline_ = makePipeline(
            runtime_, *compositePipelineLayout_, "hybrid_composite");

        const std::array<vk::DescriptorPoolSize, 3> sizes{{
            { .type = vk::DescriptorType::eStorageBuffer,
                .descriptorCount = 4 },
            { .type = vk::DescriptorType::eCombinedImageSampler,
                .descriptorCount = 4 },
            { .type = vk::DescriptorType::eStorageImage,
                .descriptorCount = 1 }
        }};
        pool_ = runtime_.device->createDescriptorPoolUnique({
            .maxSets = 4,
            .poolSizeCount = static_cast<uint32_t>(sizes.size()),
            .pPoolSizes = sizes.data()
        }, nullptr, runtime_.dld);
        const std::array<vk::DescriptorSetLayout, 3> layouts{{
            *coreLayout_, *blurLayout_, *compositeLayout_
        }};
        const auto sets = runtime_.device->allocateDescriptorSets({
            .descriptorPool = *pool_,
            .descriptorSetCount = static_cast<uint32_t>(layouts.size()),
            .pSetLayouts = layouts.data()
        }, runtime_.dld);
        coreSet_ = sets[0];
        blurSet_ = sets[1];
        compositeSet_ = sets[2];
    }

    ~MaskRenderer()
    {
        if (runtime_.device)
            runtime_.device->waitIdle(runtime_.dld);
    }

    void resize(vk::Extent2D low, vk::Extent2D high)
    {
        if (low == lowExtent_ && high == highExtent_ && resourcesReady_)
            return;
        runtime_.device->waitIdle(runtime_.dld);
        destroyResources();
        lowExtent_ = low;
        highExtent_ = high;
        const auto lowSize = static_cast<vk::DeviceSize>(
            static_cast<size_t>(low.width) * low.height * sizeof(float));
        auto core = createStorageBuffer(runtime_, lowSize);
        coreBuffer_ = std::move(core.first);
        coreMemory_ = std::move(core.second);
        auto alpha = createStorageBuffer(runtime_, lowSize);
        alphaBuffer_ = std::move(alpha.first);
        alphaMemory_ = std::move(alpha.second);

        auto output = createStorageImage(runtime_, high,
            vk::Format::eR32G32B32A32Sfloat,
            vk::ImageUsageFlagBits::eStorage |
            vk::ImageUsageFlagBits::eSampled);
        finalImage_ = std::move(output.first);
        finalMemory_ = std::move(output.second);
        finalView_ = vkutil::createImageView(runtime_.dld, *runtime_.device,
            *finalImage_, vk::Format::eR32G32B32A32Sfloat, 1);

        const vk::DescriptorBufferInfo coreInfo{
            .buffer = *coreBuffer_, .offset = 0, .range = VK_WHOLE_SIZE
        };
        const vk::DescriptorBufferInfo alphaInfo{
            .buffer = *alphaBuffer_, .offset = 0, .range = VK_WHOLE_SIZE
        };
        const vk::DescriptorImageInfo outputInfo{
            .imageView = *finalView_,
            .imageLayout = vk::ImageLayout::eGeneral
        };
        const std::array<vk::WriteDescriptorSet, 4> writes{{
            { .dstSet = coreSet_, .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                .pBufferInfo = &coreInfo },
            { .dstSet = blurSet_, .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                .pBufferInfo = &coreInfo },
            { .dstSet = blurSet_, .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                .pBufferInfo = &alphaInfo },
            { .dstSet = compositeSet_, .dstBinding = 2,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                .pBufferInfo = &alphaInfo }
        }};
        runtime_.device->updateDescriptorSets(
            static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr,
            runtime_.dld);
        const vk::WriteDescriptorSet outputWrite{
            .dstSet = compositeSet_,
            .dstBinding = 3,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageImage,
            .pImageInfo = &outputInfo
        };
        runtime_.device->updateDescriptorSets(
            1, &outputWrite, 0, nullptr, runtime_.dld);
        initialized_ = false;
        resourcesReady_ = true;
    }

    void record(
        vk::CommandBuffer command,
        const std::vector<uint32_t>& selected,
        vk::ImageView easuView,
        vk::ImageView neuralView
    ) {
        MaskPush push{};
        push.width = lowExtent_.width;
        push.height = lowExtent_.height;
        push.tileSize = tileSize_;
        push.tilesX = (lowExtent_.width + tileSize_ - 1) / tileSize_;
        for (const uint32_t index : selected) {
            if (index < kMaskTiles)
                push.mask[index / 32] |= 1U << (index % 32);
        }
        const uint32_t groupsX = (lowExtent_.width + 7) / 8;
        const uint32_t groupsY = (lowExtent_.height + 7) / 8;

        auto dispatch = [&](const vk::Pipeline& pipeline,
                            const vk::PipelineLayout& layout,
                            vk::DescriptorSet set) {
            command.bindPipeline(
                vk::PipelineBindPoint::eCompute, pipeline, runtime_.dld);
            command.bindDescriptorSets(
                vk::PipelineBindPoint::eCompute, layout, 0, { set }, {},
                runtime_.dld);
            command.pushConstants(layout, vk::ShaderStageFlagBits::eCompute,
                0, sizeof(push), &push, runtime_.dld);
            command.dispatch(groupsX, groupsY, 1, runtime_.dld);
            memoryBarrier(runtime_, command,
                vk::AccessFlagBits::eShaderWrite,
                vk::AccessFlagBits::eShaderRead |
                    vk::AccessFlagBits::eShaderWrite);
        };
        dispatch(*corePipeline_, *corePipelineLayout_, coreSet_);
        dispatch(*blurPipeline_, *blurPipelineLayout_, blurSet_);

        const vk::DescriptorImageInfo easuInfo{
            .sampler = *sampler_,
            .imageView = easuView,
            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        };
        const vk::DescriptorImageInfo neuralInfo{
            .sampler = *sampler_,
            .imageView = neuralView,
            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        };
        const std::array<vk::WriteDescriptorSet, 2> imageWrites{{
            { .dstSet = compositeSet_, .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .pImageInfo = &easuInfo },
            { .dstSet = compositeSet_, .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                .pImageInfo = &neuralInfo }
        }};
        runtime_.device->updateDescriptorSets(
            static_cast<uint32_t>(imageWrites.size()), imageWrites.data(),
            0, nullptr, runtime_.dld);

        const vk::ImageMemoryBarrier begin{
            .srcAccessMask = initialized_
                ? vk::AccessFlags{vk::AccessFlagBits::eShaderRead}
                : vk::AccessFlags{},
            .dstAccessMask = vk::AccessFlagBits::eShaderWrite,
            .oldLayout = initialized_
                ? vk::ImageLayout::eShaderReadOnlyOptimal
                : vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eGeneral,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = *finalImage_,
            .subresourceRange = {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .levelCount = 1,
                .layerCount = 1
            }
        };
        command.pipelineBarrier(
            initialized_ ? vk::PipelineStageFlagBits::eFragmentShader
                         : vk::PipelineStageFlagBits::eTopOfPipe,
            vk::PipelineStageFlagBits::eComputeShader,
            {}, {}, {}, { begin }, runtime_.dld);

        CompositePush compositePush{
            highExtent_.width, highExtent_.height,
            lowExtent_.width, lowExtent_.height,
            tileSize_, push.tilesX, {}
        };
        std::memcpy(compositePush.mask, push.mask, sizeof(compositePush.mask));
        command.bindPipeline(vk::PipelineBindPoint::eCompute,
            *compositePipeline_, runtime_.dld);
        command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
            *compositePipelineLayout_, 0, { compositeSet_ }, {},
            runtime_.dld);
        command.pushConstants(*compositePipelineLayout_,
            vk::ShaderStageFlagBits::eCompute, 0, sizeof(compositePush),
            &compositePush, runtime_.dld);
        command.dispatch((highExtent_.width + 7) / 8,
            (highExtent_.height + 7) / 8, 1, runtime_.dld);

        const vk::ImageMemoryBarrier end{
            .srcAccessMask = vk::AccessFlagBits::eShaderWrite,
            .dstAccessMask = vk::AccessFlagBits::eShaderRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = *finalImage_,
            .subresourceRange = {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .levelCount = 1,
                .layerCount = 1
            }
        };
        command.pipelineBarrier(
            vk::PipelineStageFlagBits::eComputeShader,
            vk::PipelineStageFlagBits::eFragmentShader,
            {}, {}, {}, { end }, runtime_.dld);
        initialized_ = true;
    }

    vk::ImageView view() const
    {
        return finalView_ ? *finalView_ : vk::ImageView{};
    }

private:
    void destroyResources()
    {
        resourcesReady_ = false;
        initialized_ = false;
        finalView_ = {};
        finalImage_ = {};
        finalMemory_ = {};
        alphaBuffer_ = {};
        alphaMemory_ = {};
        coreBuffer_ = {};
        coreMemory_ = {};
    }

    Runtime& runtime_;
    uint32_t tileSize_{};
    vk::Extent2D lowExtent_{};
    vk::Extent2D highExtent_{};
    vk::UniqueSampler sampler_;
    vk::UniqueDescriptorSetLayout coreLayout_;
    vk::UniquePipelineLayout corePipelineLayout_;
    vk::UniqueDescriptorSetLayout blurLayout_;
    vk::UniquePipelineLayout blurPipelineLayout_;
    vk::UniqueDescriptorSetLayout compositeLayout_;
    vk::UniquePipelineLayout compositePipelineLayout_;
    vk::UniqueDescriptorPool pool_;
    vk::DescriptorSet coreSet_{};
    vk::DescriptorSet blurSet_{};
    vk::DescriptorSet compositeSet_{};
    vk::UniquePipeline corePipeline_;
    vk::UniquePipeline blurPipeline_;
    vk::UniquePipeline compositePipeline_;
    vk::UniqueBuffer coreBuffer_;
    vk::UniqueDeviceMemory coreMemory_;
    vk::UniqueBuffer alphaBuffer_;
    vk::UniqueDeviceMemory alphaMemory_;
    vk::UniqueImage finalImage_;
    vk::UniqueDeviceMemory finalMemory_;
    vk::UniqueImageView finalView_;
    bool initialized_{};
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
    std::vector<float> features;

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
          easu(runtime_, input, output, options.sharpening, options.sharpness),
          mask(runtime_, options.tileSize)
    {
        std::string error;
        gateModel = loadGateModel(options.gatePath, error);
        if (!gateModel.valid)
            throw std::runtime_error(error);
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
        std::filesystem::path modelPath(options.modelPath);
        std::error_code ec;
        if (std::filesystem::is_directory(modelPath, ec))
            modelPath /= "model.ofg";
        neural = std::make_unique<NeuralTileRenderer>(runtime, modelPath.string());
        gatePass = std::make_unique<GateFeaturePass>(
            runtime, input.width, input.height, options.tileSize);
        preparePool = vkutil::createCommandPool(
            runtime.dld, *runtime.device, runtime.queueFamily, true);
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
            gatePass->resize(input.width, input.height, options.tileSize);
        supported = input.width != 0 && input.height != 0 &&
            output.width == input.width * 2 &&
            output.height == input.height * 2 &&
            gatePass->tileCount() <= kMaskTiles;
        if (supported) {
            neural->resize(input, output, options.tileSize);
            mask.resize(input, output);
        }
        selector.reset();
        selected.clear();
        gateAttempted = false;
        useHybrid = false;
    }

    bool prepare(Runtime&, const Frame& frame, std::string& error)
    {
        gateAttempted = false;
        useHybrid = false;
        selected.clear();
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

        prepareCommand->reset({}, runtime.dld);
        prepareCommand->begin(
            { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
            runtime.dld);
        easu.record(*prepareCommand, frame.view, frame.extent);
        memoryBarrier(runtime, *prepareCommand,
            vk::AccessFlagBits::eShaderWrite,
            vk::AccessFlagBits::eShaderRead);
        GateFeatureInputs inputs{
            .low = frame.view,
            .easu = easu.view(),
            .swapRedBlue = false
        };
        std::string gateError;
        const bool gateRecorded =
            gatePass->record(*prepareCommand, inputs, gateError);
        prepareCommand->end(runtime.dld);

        runtime.device->resetFences(*prepareFence, runtime.dld);
        runtime.queue.submit({{
            .commandBufferCount = 1,
            .pCommandBuffers = &*prepareCommand
        }}, *prepareFence, runtime.dld);
        if (runtime.device->waitForFences(
                *prepareFence, true, UINT64_MAX, runtime.dld) !=
            vk::Result::eSuccess) {
            fallbackReason = "gate fence wait failed";
            return true;
        }
        gateAttempted = true;
        if (!gateRecorded) {
            fallbackReason = gateError.empty()
                ? "gate feature pass failed" : gateError;
            return true;
        }
        std::string readError;
        if (!gatePass->read(features, readError)) {
            fallbackReason = readError;
            return true;
        }
        const uint32_t tiles = gatePass->tileCount();
        if (features.size() < static_cast<size_t>(tiles) * 31) {
            fallbackReason = "gate feature buffer is short";
            return true;
        }
        std::vector<float> scores(tiles, 0.0F);
        for (uint32_t i = 0; i < tiles; ++i) {
            scores[i] = gateModel.score(&features[static_cast<size_t>(i) * 31]);
            if (!std::isfinite(scores[i])) {
                fallbackReason = "non-finite gate score";
                return true;
            }
        }
        if (gateModel.hasOod) {
            std::vector<float> distances(tiles);
            for (uint32_t i = 0; i < tiles; ++i) {
                distances[i] = gateModel.oodDistance(
                    &features[static_cast<size_t>(i) * 31]);
                if (!std::isfinite(distances[i])) {
                    fallbackReason = "non-finite gate OOD distance";
                    return true;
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
                return true;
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
                return true;
            }
        }
        selected = selector.select(scores, false);
        useHybrid = !selected.empty();
        if (!useHybrid)
            fallbackReason = "gate selected no tiles";
        return true;
    }

    void record(
        vk::CommandBuffer command,
        vk::ImageView input,
        vk::Extent2D inputExtent_
    )
    {
        if (useHybrid) {
            std::string error;
            if (neural->record(command, input, inputExtent_, selected,
                    easu.view(), false, error)) {
                mask.record(command, selected, easu.view(), neural->view());
                return;
            }
            fallbackReason = error;
            useHybrid = false;
            selected.clear();
        }
        if (!gateAttempted)
            easu.record(command, input, inputExtent_);
    }

    vk::ImageView view() const
    {
        return useHybrid ? mask.view() : easu.view();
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

vk::Extent2D HybridUpscaler::outputExtent() const
{
    return impl_->outputExtent;
}

bool HybridUpscaler::hybridActive() const
{
    return impl_->useHybrid;
}

uint32_t HybridUpscaler::selectedTiles() const
{
    return static_cast<uint32_t>(impl_->selected.size());
}

bool HybridUpscaler::lastSceneCut() const
{
    return impl_->selector.lastSceneCut();
}

uint32_t HybridUpscaler::tileCount() const
{
    return impl_->gatePass ? impl_->gatePass->tileCount() : 0;
}

const char* HybridUpscaler::fallbackReason() const
{
    return impl_->fallbackReason.c_str();
}

} // namespace openfg::scaler
