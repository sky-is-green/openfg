/* SPDX-License-Identifier: MIT */

#include "neural_tiled.hpp"

#include "openfg_shaders.hpp"
#include "vkutil/vkutil.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openfg::scaler {
namespace {

constexpr uint32_t kRelu = 1U;
constexpr uint32_t kResidual = 2U;
constexpr uint32_t kMaxChannels = 20;
constexpr uint32_t kMaxMaskTiles = 512;

struct OfgHeader {
    char magic[8];
    uint32_t version;
    uint32_t scale;
    uint32_t channels;
    uint32_t blocks;
    uint32_t inputChannels;
    uint32_t outputChannels;
};
static_assert(sizeof(OfgHeader) == 32, "unexpected .ofg header size");

struct Layer {
    uint32_t inChannels{};
    uint32_t outChannels{};
    uint32_t weightOffset{};
    uint32_t biasOffset{};
    uint32_t flags{};
};

struct ConvPushTile {
    uint32_t width;
    uint32_t height;
    uint32_t inChannels;
    uint32_t outChannels;
    uint32_t weightOffset;
    uint32_t biasOffset;
    uint32_t flags;
    uint32_t tileSize;
    uint32_t expand;
    uint32_t tilesX;
    uint32_t mask[16];
};

struct PreparePush {
    uint32_t width;
    uint32_t height;
    uint32_t swapRedBlue;
    uint32_t easuInput;
};

struct ShufflePush {
    uint32_t width;
    uint32_t height;
    uint32_t outWidth;
    uint32_t outHeight;
    uint32_t scale;
    uint32_t addBaseline;
    uint32_t pad1;
    uint32_t pad2;
};

vk::UniquePipeline makePipeline(
    const Runtime& runtime,
    const vk::PipelineLayout& layout,
    std::string_view name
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

void writeConvSet(
    Runtime& runtime,
    vk::DescriptorSet set,
    const vk::DescriptorBufferInfo& weights,
    const vk::DescriptorBufferInfo& input,
    const vk::DescriptorBufferInfo& output,
    const vk::DescriptorBufferInfo& residual
) {
    const std::array<vk::WriteDescriptorSet, 4> writes{{
        { .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = &weights },
        { .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = &input },
        { .dstSet = set, .dstBinding = 2, .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = &output },
        { .dstSet = set, .dstBinding = 3, .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = &residual }
    }};
    runtime.device->updateDescriptorSets(
        4, writes.data(), 0, nullptr, runtime.dld);
}

} // namespace

struct NeuralTileRenderer::Impl {
    Runtime& runtime;
    uint32_t channels{};
    uint32_t blocks{};
    std::vector<float> weights;
    std::vector<Layer> layers;

    vk::UniqueDescriptorSetLayout prepareLayout;
    vk::UniquePipelineLayout preparePipelineLayout;
    vk::UniqueDescriptorSetLayout convLayout;
    vk::UniquePipelineLayout convPipelineLayout;
    vk::UniqueDescriptorSetLayout shuffleLayout;
    vk::UniquePipelineLayout shufflePipelineLayout;
    vk::UniqueDescriptorPool descriptorPool;

    vk::DescriptorSet prepareSet{};
    vk::DescriptorSet convHead{};
    vk::DescriptorSet convBA{};
    vk::DescriptorSet convCA{};
    vk::DescriptorSet convAC{};
    vk::DescriptorSet convAB{};
    vk::DescriptorSet shuffleSet{};

    vk::UniquePipeline preparePipeline;
    vk::UniquePipeline convPipeline;
    vk::UniquePipeline shufflePipeline;
    vk::UniqueSampler sampler;

    vk::UniqueBuffer weightBuffer;
    vk::UniqueDeviceMemory weightMemory;
    vk::DeviceSize weightBufferSize{};
    vk::UniqueBuffer planesA;
    vk::UniqueDeviceMemory planesAMemory;
    vk::UniqueBuffer planesB;
    vk::UniqueDeviceMemory planesBMemory;
    vk::UniqueBuffer planesC;
    vk::UniqueDeviceMemory planesCMemory;

    vk::UniqueImage outputImage;
    vk::UniqueDeviceMemory outputMemory;
    vk::UniqueImageView outputView;

    vk::Extent2D inputExtent{};
    vk::Extent2D outputExtent{};
    uint32_t tileSize{};
    bool swapRedBlue{};
    bool initialized{};
    bool resourcesReady{};
    bool valid{};
    bool residual{};
    uint32_t inputChannels{3};

    Impl(Runtime& runtime_, const std::string& modelPath)
        : runtime{runtime_}
    {
        loadModel(modelPath);
        sampler = vkutil::createSampler(
            runtime.dld, *runtime.device,
            vk::SamplerAddressMode::eClampToEdge,
            vk::CompareOp::eNever, false);
        createLayouts();
        createDescriptors();
        createPipelines();
    }

    ~Impl()
    {
        if (runtime.device)
            runtime.device->waitIdle(runtime.dld);
        destroyResources();
    }

    void loadModel(const std::string& path)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input)
            throw std::runtime_error("cannot open neural model " + path);
        OfgHeader header{};
        input.read(reinterpret_cast<char*>(&header), sizeof(header));
        if (input.gcount() != static_cast<std::streamsize>(sizeof(header)))
            throw std::runtime_error("truncated neural model " + path);
        if (std::memcmp(header.magic, "OFGNEUR1", 8) != 0)
            throw std::runtime_error("not an .ofg model: " + path);
        if (header.version != 1 && header.version != 2)
            throw std::runtime_error(
                "unsupported .ofg version " + std::to_string(header.version));
        residual = header.version == 2;
        const bool channelsOk = header.inputChannels == 3 ||
            (residual && header.inputChannels == 6);
        if (header.scale != 2 || !channelsOk ||
            header.outputChannels != 12 ||
            header.channels < 1 || header.channels > kMaxChannels)
            throw std::runtime_error(
                "unsupported .ofg architecture in " + path);
        channels = header.channels;
        blocks = header.blocks;
        inputChannels = header.inputChannels;
        size_t expected = static_cast<size_t>(header.channels) *
            inputChannels * 9 + header.channels;
        for (uint32_t block = 0; block < blocks; block++)
            expected += 2 * (
                static_cast<size_t>(header.channels) * header.channels * 9 +
                header.channels);
        expected += static_cast<size_t>(header.channels) * 12 * 9 + 12;
        weights.resize(expected);
        input.read(reinterpret_cast<char*>(weights.data()),
            static_cast<std::streamsize>(expected * sizeof(float)));
        if (input.gcount() !=
            static_cast<std::streamsize>(expected * sizeof(float)))
            throw std::runtime_error("truncated neural weights " + path);
        if (input.peek() != std::char_traits<char>::eof())
            throw std::runtime_error(
                "unexpected data after neural weights " + path);

        uint32_t offset = 0;
        auto addLayer = [&](uint32_t in, uint32_t out, uint32_t flags) {
            Layer layer;
            layer.inChannels = in;
            layer.outChannels = out;
            layer.weightOffset = offset;
            offset += out * in * 9;
            layer.biasOffset = offset;
            offset += out;
            layer.flags = flags;
            layers.push_back(layer);
        };
        addLayer(inputChannels, channels, 0);
        for (uint32_t block = 0; block < blocks; block++) {
            addLayer(channels, channels, kRelu);
            addLayer(channels, channels, kResidual);
        }
        addLayer(channels, 12, 0);
        if (offset != expected)
            throw std::runtime_error("invalid .ofg layer layout");
    }

    void createLayouts()
    {
        const std::array<vk::DescriptorSetLayoutBinding, 5> prepareBindings{{
            { .binding = 0, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 1, .descriptorType = vk::DescriptorType::eSampler, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 2, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 3, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 4, .descriptorType = vk::DescriptorType::eSampler, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute }
        }};
        auto prepare = vkutil::createLayout(runtime.dld, *runtime.device,
            { prepareBindings.begin(), prepareBindings.end() },
            sizeof(PreparePush));
        prepareLayout = std::move(prepare.first);
        preparePipelineLayout = std::move(prepare.second);

        const std::array<vk::DescriptorSetLayoutBinding, 4> convBindings{{
            { .binding = 0, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 1, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 2, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 3, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute }
        }};
        auto conv = vkutil::createLayout(runtime.dld, *runtime.device,
            { convBindings.begin(), convBindings.end() },
            sizeof(ConvPushTile));
        convLayout = std::move(conv.first);
        convPipelineLayout = std::move(conv.second);

        const std::array<vk::DescriptorSetLayoutBinding, 4> shuffleBindings{{
            { .binding = 0, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 1, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 2, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 3, .descriptorType = vk::DescriptorType::eSampler, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute }
        }};
        auto shuffle = vkutil::createLayout(runtime.dld, *runtime.device,
            { shuffleBindings.begin(), shuffleBindings.end() },
            sizeof(ShufflePush));
        shuffleLayout = std::move(shuffle.first);
        shufflePipelineLayout = std::move(shuffle.second);
    }

    void createDescriptors()
    {
        const std::array<vk::DescriptorPoolSize, 4> sizes{{
            { .type = vk::DescriptorType::eStorageBuffer, .descriptorCount = 24 },
            { .type = vk::DescriptorType::eSampler, .descriptorCount = 3 },
            { .type = vk::DescriptorType::eSampledImage, .descriptorCount = 3 },
            { .type = vk::DescriptorType::eStorageImage, .descriptorCount = 1 }
        }};
        descriptorPool = runtime.device->createDescriptorPoolUnique({
            .maxSets = 8,
            .poolSizeCount = static_cast<uint32_t>(sizes.size()),
            .pPoolSizes = sizes.data()
        }, nullptr, runtime.dld);
        const std::array<vk::DescriptorSetLayout, 7> layouts{{
            *prepareLayout, *convLayout, *convLayout, *convLayout,
            *convLayout, *convLayout, *shuffleLayout
        }};
        const auto sets = runtime.device->allocateDescriptorSets({
            .descriptorPool = *descriptorPool,
            .descriptorSetCount = static_cast<uint32_t>(layouts.size()),
            .pSetLayouts = layouts.data()
        }, runtime.dld);
        prepareSet = sets[0];
        convHead = sets[1];
        convBA = sets[2];
        convCA = sets[3];
        convAC = sets[4];
        convAB = sets[5];
        shuffleSet = sets[6];
        const vk::DescriptorImageInfo samplerInfo{ .sampler = *sampler };
        const std::array<vk::WriteDescriptorSet, 3> samplerWrites{{
            { .dstSet = prepareSet,
                .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eSampler,
                .pImageInfo = &samplerInfo },
            { .dstSet = prepareSet,
                .dstBinding = 4,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eSampler,
                .pImageInfo = &samplerInfo },
            { .dstSet = shuffleSet,
                .dstBinding = 3,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eSampler,
                .pImageInfo = &samplerInfo }
        }};
        runtime.device->updateDescriptorSets(
            static_cast<uint32_t>(samplerWrites.size()),
            samplerWrites.data(), 0, nullptr, runtime.dld);
    }

    void createPipelines()
    {
        preparePipeline = makePipeline(
            runtime, *preparePipelineLayout, "neural_prepare");
        convPipeline = makePipeline(
            runtime, *convPipelineLayout, "neural_conv_tile");
        shufflePipeline = makePipeline(
            runtime, *shufflePipelineLayout, "neural_shuffle");
    }

    std::pair<vk::UniqueBuffer, vk::UniqueDeviceMemory> createStorageBuffer(
        vk::DeviceSize size
    ) {
        const vk::BufferCreateInfo info{
            .size = size,
            .usage = vk::BufferUsageFlagBits::eStorageBuffer |
                vk::BufferUsageFlagBits::eTransferSrc |
                vk::BufferUsageFlagBits::eTransferDst,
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

    void createBuffers()
    {
        const size_t spatial =
            static_cast<size_t>(inputExtent.width) * inputExtent.height;
        const size_t bufferChannels = std::max<size_t>(channels, 12);
        const auto size = static_cast<vk::DeviceSize>(
            spatial * bufferChannels * sizeof(float));
        auto a = createStorageBuffer(size);
        planesA = std::move(a.first);
        planesAMemory = std::move(a.second);
        auto b = createStorageBuffer(size);
        planesB = std::move(b.first);
        planesBMemory = std::move(b.second);
        auto c = createStorageBuffer(size);
        planesC = std::move(c.first);
        planesCMemory = std::move(c.second);

        weightBufferSize =
            static_cast<vk::DeviceSize>(weights.size() * sizeof(float));
        auto weightsBuffer = vkutil::createBuffer(runtime.dld, *runtime.device,
            runtime.physical, vk::BufferUsageFlagBits::eStorageBuffer,
            weights.data(), static_cast<size_t>(weightBufferSize));
        weightBuffer = std::move(weightsBuffer.first);
        weightMemory = std::move(weightsBuffer.second);
    }

    void createOutput()
    {
        outputImage = vkutil::createImage(runtime.dld, *runtime.device,
            outputExtent, vk::Format::eR8G8B8A8Unorm, 1,
            vk::ImageUsageFlagBits::eSampled |
            vk::ImageUsageFlagBits::eStorage);
        const auto requirements =
            runtime.device->getImageMemoryRequirements(*outputImage, runtime.dld);
        outputMemory = vkutil::allocateMemory(runtime.dld, *runtime.device,
            runtime.physical, requirements.size, requirements.memoryTypeBits);
        runtime.device->bindImageMemory(*outputImage, *outputMemory, 0,
            runtime.dld);
        outputView = vkutil::createImageView(runtime.dld, *runtime.device,
            *outputImage, vk::Format::eR8G8B8A8Unorm, 1);
        initialized = false;
    }

    void writeBufferDescriptors()
    {
        const vk::DescriptorBufferInfo weightInfo{
            .buffer = *weightBuffer, .offset = 0, .range = weightBufferSize
        };
        const vk::DescriptorBufferInfo aInfo{
            .buffer = *planesA, .offset = 0, .range = VK_WHOLE_SIZE
        };
        const vk::DescriptorBufferInfo bInfo{
            .buffer = *planesB, .offset = 0, .range = VK_WHOLE_SIZE
        };
        const vk::DescriptorBufferInfo cInfo{
            .buffer = *planesC, .offset = 0, .range = VK_WHOLE_SIZE
        };
        writeConvSet(runtime, convHead, weightInfo, aInfo, bInfo, bInfo);
        writeConvSet(runtime, convBA, weightInfo, bInfo, aInfo, aInfo);
        writeConvSet(runtime, convCA, weightInfo, cInfo, aInfo, aInfo);
        writeConvSet(runtime, convAC, weightInfo, aInfo, cInfo, bInfo);
        writeConvSet(runtime, convAB, weightInfo, aInfo, bInfo, cInfo);
        const vk::DescriptorBufferInfo prepareOutput{
            .buffer = *planesA, .offset = 0, .range = VK_WHOLE_SIZE
        };
        const vk::WriteDescriptorSet prepareWrite{
            .dstSet = prepareSet,
            .dstBinding = 2,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = &prepareOutput
        };
        runtime.device->updateDescriptorSets(
            1, &prepareWrite, 0, nullptr, runtime.dld);
        const vk::DescriptorBufferInfo shuffleInput{
            .buffer = *planesA, .offset = 0, .range = VK_WHOLE_SIZE
        };
        const vk::DescriptorImageInfo outputInfo{
            .imageView = *outputView,
            .imageLayout = vk::ImageLayout::eGeneral
        };
        const std::array<vk::WriteDescriptorSet, 2> shuffleWrites{{
            { .dstSet = shuffleSet, .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                 .pBufferInfo = &shuffleInput },
            { .dstSet = shuffleSet, .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageImage,
                 .pImageInfo = &outputInfo }
        }};
        runtime.device->updateDescriptorSets(
            static_cast<uint32_t>(shuffleWrites.size()), shuffleWrites.data(),
            0, nullptr, runtime.dld);
    }

    void updatePrepareImage(vk::ImageView input)
    {
        const vk::DescriptorImageInfo inputInfo{
            .imageView = input,
            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        };
        const vk::WriteDescriptorSet write{
            .dstSet = prepareSet,
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eSampledImage,
            .pImageInfo = &inputInfo
        };
        runtime.device->updateDescriptorSets(
            1, &write, 0, nullptr, runtime.dld);
    }

    void updatePrepareBaseline(vk::ImageView baseline)
    {
        const vk::DescriptorImageInfo baselineInfo{
            .imageView = baseline,
            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        };
        const vk::WriteDescriptorSet write{
            .dstSet = prepareSet,
            .dstBinding = 3,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eSampledImage,
            .pImageInfo = &baselineInfo
        };
        runtime.device->updateDescriptorSets(
            1, &write, 0, nullptr, runtime.dld);
    }

    void updateShuffleBaseline(vk::ImageView baseline)
    {
        const vk::DescriptorImageInfo baselineInfo{
            .imageView = baseline,
            .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal
        };
        const vk::WriteDescriptorSet write{
            .dstSet = shuffleSet,
            .dstBinding = 2,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eSampledImage,
            .pImageInfo = &baselineInfo
        };
        runtime.device->updateDescriptorSets(
            1, &write, 0, nullptr, runtime.dld);
    }

    void bufferBarrier(vk::CommandBuffer command)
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

    void destroyResources()
    {
        resourcesReady = false;
        outputView = {};
        outputImage = {};
        outputMemory = {};
        planesC = {};
        planesCMemory = {};
        planesB = {};
        planesBMemory = {};
        planesA = {};
        planesAMemory = {};
        weightBuffer = {};
        weightMemory = {};
        initialized = false;
    }

    void resize(vk::Extent2D input, vk::Extent2D output, uint32_t tile)
    {
        if (input == inputExtent && output == outputExtent &&
            tile == tileSize && resourcesReady)
            return;
        runtime.device->waitIdle(runtime.dld);
        destroyResources();
        inputExtent = input;
        outputExtent = output;
        tileSize = tile;
        valid = input.width != 0 && input.height != 0 && tileSize != 0 &&
            output.width == input.width * 2 &&
            output.height == input.height * 2;
        if (!valid)
            return;
        createBuffers();
        createOutput();
        writeBufferDescriptors();
        resourcesReady = true;
    }

    uint32_t tileCount() const
    {
        if (inputExtent.width == 0 || inputExtent.height == 0 || tileSize == 0)
            return 0;
        const uint32_t tilesX = (inputExtent.width + tileSize - 1) / tileSize;
        const uint32_t tilesY = (inputExtent.height + tileSize - 1) / tileSize;
        return tilesX * tilesY;
    }

    bool record(
        vk::CommandBuffer command,
        vk::ImageView input,
        vk::Extent2D extent,
        const std::vector<uint32_t>& selected,
        vk::ImageView baseline,
        bool swap,
        std::string& error
    )
    {
        if (!valid || !resourcesReady) {
            error = "neural tile renderer is not ready for this extent";
            return false;
        }
        if (!baseline) {
            error = "neural baseline image is required";
            return false;
        }
        if (extent != inputExtent) {
            error = "neural tile input extent changed";
            return false;
        }
        if (selected.size() > kMaxMaskTiles) {
            error = "too many selected tiles for the neural mask";
            return false;
        }
        const uint32_t tilesX = (inputExtent.width + tileSize - 1) / tileSize;
        const uint32_t tilesY = (inputExtent.height + tileSize - 1) / tileSize;
        const uint32_t count = tilesX * tilesY;
        std::array<uint32_t, 16> mask{};
        for (const uint32_t index : selected) {
            if (index >= count) {
                error = "selected tile index is out of range";
                return false;
            }
            mask[index / 32] |= 1U << (index % 32);
        }
        swapRedBlue = swap;
        updatePrepareImage(input);
        updatePrepareBaseline(baseline);
        updateShuffleBaseline(baseline);

        const vk::ImageMemoryBarrier begin{
            .srcAccessMask = initialized
                ? vk::AccessFlags{vk::AccessFlagBits::eShaderRead}
                : vk::AccessFlags{},
            .dstAccessMask = vk::AccessFlagBits::eShaderWrite,
            .oldLayout = initialized
                ? vk::ImageLayout::eShaderReadOnlyOptimal
                : vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eGeneral,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = *outputImage,
            .subresourceRange = {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .levelCount = 1,
                .layerCount = 1
            }
        };
        command.pipelineBarrier(
            initialized ? vk::PipelineStageFlagBits::eFragmentShader
                        : vk::PipelineStageFlagBits::eTopOfPipe,
            vk::PipelineStageFlagBits::eComputeShader,
            {}, {}, {}, { begin }, runtime.dld);

        PreparePush prepare{
            .width = inputExtent.width,
            .height = inputExtent.height,
            .swapRedBlue = swapRedBlue ? 1U : 0U,
            .easuInput = (residual && inputChannels == 6) ? 1U : 0U
        };
        command.bindPipeline(vk::PipelineBindPoint::eCompute,
            *preparePipeline, runtime.dld);
        command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
            *preparePipelineLayout, 0, { prepareSet }, {}, runtime.dld);
        command.pushConstants(*preparePipelineLayout,
            vk::ShaderStageFlagBits::eCompute, 0, sizeof(prepare), &prepare,
            runtime.dld);
        command.dispatch(
            (inputExtent.width + 7) / 8, (inputExtent.height + 7) / 8, 1,
            runtime.dld);

        const uint32_t inputX = (inputExtent.width + 7) / 8;
        const uint32_t inputY = (inputExtent.height + 7) / 8;
        const size_t layerCount = layers.size();
        auto convLayer = [&](size_t index, vk::DescriptorSet set) {
            const Layer& layer = layers[index];
            bufferBarrier(command);
            ConvPushTile push{
                .width = inputExtent.width,
                .height = inputExtent.height,
                .inChannels = layer.inChannels,
                .outChannels = layer.outChannels,
                .weightOffset = layer.weightOffset,
                .biasOffset = layer.biasOffset,
                .flags = layer.flags,
                .tileSize = tileSize,
                .expand = static_cast<uint32_t>(layerCount - 1 - index),
                .tilesX = tilesX,
                .mask = {}
            };
            std::memcpy(push.mask, mask.data(), sizeof(push.mask));
            command.bindPipeline(vk::PipelineBindPoint::eCompute,
                *convPipeline, runtime.dld);
            command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                *convPipelineLayout, 0, { set }, {}, runtime.dld);
            command.pushConstants(*convPipelineLayout,
                vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push,
                runtime.dld);
            command.dispatch(inputX, inputY, 1, runtime.dld);
        };
        convLayer(0, convHead);
        bool currentB = true;
        size_t layerIndex = 1;
        for (uint32_t block = 0; block < blocks; ++block) {
            convLayer(layerIndex++, currentB ? convBA : convCA);
            convLayer(layerIndex++, currentB ? convAC : convAB);
            currentB = !currentB;
        }
        convLayer(layerIndex, currentB ? convBA : convCA);
        bufferBarrier(command);

        ShufflePush shuffle{
            .width = inputExtent.width,
            .height = inputExtent.height,
            .outWidth = outputExtent.width,
            .outHeight = outputExtent.height,
            .scale = 2,
            .addBaseline = residual ? 1U : 0U,
            .pad1 = 0,
            .pad2 = 0
        };
        command.bindPipeline(vk::PipelineBindPoint::eCompute,
            *shufflePipeline, runtime.dld);
        command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
            *shufflePipelineLayout, 0, { shuffleSet }, {}, runtime.dld);
        command.pushConstants(*shufflePipelineLayout,
            vk::ShaderStageFlagBits::eCompute, 0, sizeof(shuffle), &shuffle,
            runtime.dld);
        command.dispatch(
            (outputExtent.width + 7) / 8, (outputExtent.height + 7) / 8, 1,
            runtime.dld);

        const vk::ImageMemoryBarrier end{
            .srcAccessMask = vk::AccessFlagBits::eShaderWrite,
            .dstAccessMask = vk::AccessFlagBits::eShaderRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = *outputImage,
            .subresourceRange = {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .levelCount = 1,
                .layerCount = 1
            }
        };
        command.pipelineBarrier(
            vk::PipelineStageFlagBits::eComputeShader,
            vk::PipelineStageFlagBits::eFragmentShader,
            {}, {}, {}, { end }, runtime.dld);
        initialized = true;
        return true;
    }
};

NeuralTileRenderer::NeuralTileRenderer(
    Runtime& runtime,
    const std::string& modelPath
)
    : impl_{std::make_unique<Impl>(runtime, modelPath)}
{
}

NeuralTileRenderer::~NeuralTileRenderer() = default;

void NeuralTileRenderer::resize(
    vk::Extent2D input,
    vk::Extent2D output,
    uint32_t tileSize
)
{
    impl_->resize(input, output, tileSize);
}

bool NeuralTileRenderer::record(
    vk::CommandBuffer command,
    vk::ImageView input,
    vk::Extent2D extent,
    const std::vector<uint32_t>& selected,
    vk::ImageView baseline,
    bool swapRedBlue,
    std::string& error
)
{
    return impl_->record(
        command, input, extent, selected, baseline, swapRedBlue, error);
}

vk::ImageView NeuralTileRenderer::view() const
{
    return impl_->outputView ? *impl_->outputView : vk::ImageView{};
}

vk::Extent2D NeuralTileRenderer::outputExtent() const
{
    return impl_->outputExtent;
}

bool NeuralTileRenderer::valid() const
{
    return impl_->valid;
}

uint32_t NeuralTileRenderer::tileCount() const
{
    return impl_->tileCount();
}

} // namespace openfg::scaler
