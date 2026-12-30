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
constexpr uint32_t kMaxChannels = 64;

uint16_t floatToHalf(float value)
{
    uint32_t bits{};
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = (bits >> 16U) & 0x8000U;
    const uint32_t exponent = (bits >> 23U) & 0xFFU;
    uint32_t mantissa = bits & 0x7FFFFFU;
    if (exponent == 0xFFU) {
        if (mantissa != 0U)
            return static_cast<uint16_t>(sign | 0x7E00U);
        return static_cast<uint16_t>(sign | 0x7C00U);
    }
    const int32_t unbiased = static_cast<int32_t>(exponent) - 127;
    if (unbiased > 15) {
        if (unbiased == 16 && mantissa == 0U)
            return static_cast<uint16_t>(sign | 0x7C00U);
        return static_cast<uint16_t>(sign | 0x7BFFU);
    }
    if (unbiased >= -14) {
        const uint32_t halfExp = static_cast<uint32_t>(unbiased + 15);
        uint32_t rounded = mantissa + 0x1000U;
        uint32_t halfMant = rounded >> 13U;
        if (halfMant == 0x400U) {
            halfMant = 0U;
            if (halfExp + 1U >= 31U)
                return static_cast<uint16_t>(sign | 0x7C00U);
            return static_cast<uint16_t>(sign | ((halfExp + 1U) << 10U));
        }
        if ((mantissa & 0x1FFFU) == 0x1000U && (halfMant & 1U) == 0U)
            halfMant &= ~1U;
        return static_cast<uint16_t>(sign | (halfExp << 10U) | halfMant);
    }
    if (unbiased < -25)
        return static_cast<uint16_t>(sign);
    // Subnormal half: shift the implicit 1 into the mantissa.
    mantissa |= 0x800000U;
    const int32_t shift = -14 - unbiased + 13;
    if (shift >= 32)
        return static_cast<uint16_t>(sign);
    uint32_t rounded = mantissa + (1U << (shift - 1));
    uint32_t halfMant = rounded >> shift;
    return static_cast<uint16_t>(sign | halfMant);
}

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
    uint32_t blocksX;
    uint32_t activeOffset;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
};

struct PreparePush {
    uint32_t width;
    uint32_t height;
    uint32_t swapRedBlue;
    uint32_t easuInput;
    uint32_t blocksX;
    uint32_t activeOffset;
    uint32_t scale;
    uint32_t pad1;
};

struct ShufflePush {
    uint32_t width;
    uint32_t height;
    uint32_t outWidth;
    uint32_t outHeight;
    uint32_t scale;
    uint32_t addBaseline;
    uint32_t blocksX;
    uint32_t activeOffset;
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
    const vk::DescriptorBufferInfo& residual,
    const vk::DescriptorBufferInfo& mask
) {
    const std::array<vk::WriteDescriptorSet, 5> writes{{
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
            .pBufferInfo = &residual },
        { .dstSet = set, .dstBinding = 4, .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = &mask }
    }};
    runtime.device->updateDescriptorSets(
        5, writes.data(), 0, nullptr, runtime.dld);
}

} // namespace

struct NeuralTileRenderer::Impl {
    Runtime& runtime;
    uint32_t channels{};
    uint32_t blocks{};
    uint32_t scale{2};
    uint32_t outputChannels{12};
    std::vector<uint16_t> weights;
    std::vector<float> floatWeights;
    bool halfWeights{};
    std::vector<Layer> layers;

    vk::UniqueDescriptorSetLayout prepareLayout;
    vk::UniquePipelineLayout preparePipelineLayout;
    vk::UniqueDescriptorSetLayout convLayout;
    vk::UniquePipelineLayout convPipelineLayout;
    vk::UniqueDescriptorSetLayout shuffleLayout;
    vk::UniquePipelineLayout shufflePipelineLayout;
    vk::UniqueDescriptorPool descriptorPool;

    struct Slot {
        vk::UniqueBuffer activeBuffer;
        vk::UniqueDeviceMemory activeMemory;
        vk::DeviceSize activeBufferSize{};
        void* activeMapped{};
        vk::UniqueBuffer indirectBaseBuffer;
        vk::UniqueDeviceMemory indirectBaseMemory;
        void* indirectBaseMapped{};
        vk::UniqueBuffer indirectHaloBuffer;
        vk::UniqueDeviceMemory indirectHaloMemory;
        void* indirectHaloMapped{};
        vk::UniqueBuffer indirectExpandedBuffer;
        vk::UniqueDeviceMemory indirectExpandedMemory;
        void* indirectExpandedMapped{};
        vk::UniqueImage outputImage;
        vk::UniqueDeviceMemory outputMemory;
        vk::UniqueImageView outputView;
        vk::DescriptorSet prepareSet{};
        vk::DescriptorSet convHead{};
        vk::DescriptorSet convBA{};
        vk::DescriptorSet convCA{};
        vk::DescriptorSet convAC{};
        vk::DescriptorSet convAB{};
        vk::DescriptorSet shuffleSet{};
        bool initialized{};
    };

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
    uint32_t blocksX{};
    uint32_t blocksY{};
    uint32_t blockCount{};
    uint32_t frameRingSize{1};
    uint32_t currentSlot{};
    std::vector<Slot> slots;

    vk::Extent2D inputExtent{};
    vk::Extent2D outputExtent{};
    uint32_t tileSize{};
    bool swapRedBlue{};
    bool resourcesReady{};
    bool valid{};
    bool residual{};
    uint32_t inputChannels{3};

    Impl(
        Runtime& runtime_,
        const std::string& modelPath,
        uint32_t ringSize
    )
        : runtime{runtime_},
          frameRingSize{std::max<uint32_t>(1, ringSize)}
    {
        slots.resize(frameRingSize);
        halfWeights = runtime.shaderFloat16 && runtime.storage16;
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
        if (header.scale < 2 || header.scale > 4 || !channelsOk ||
            header.outputChannels != 3 * header.scale * header.scale ||
            header.channels < 1 || header.channels > kMaxChannels)
            throw std::runtime_error(
                "unsupported .ofg architecture in " + path);
        channels = header.channels;
        blocks = header.blocks;
        scale = header.scale;
        outputChannels = header.outputChannels;
        inputChannels = header.inputChannels;
        size_t expected = static_cast<size_t>(header.channels) *
            inputChannels * 9 + header.channels;
        for (uint32_t block = 0; block < blocks; block++)
            expected += 2 * (
                static_cast<size_t>(header.channels) * header.channels * 9 +
                header.channels);
        expected += static_cast<size_t>(header.channels) *
            outputChannels * 9 + outputChannels;
        std::vector<float> raw(expected);
        input.read(reinterpret_cast<char*>(raw.data()),
            static_cast<std::streamsize>(expected * sizeof(float)));
        if (input.gcount() !=
            static_cast<std::streamsize>(expected * sizeof(float)))
            throw std::runtime_error("truncated neural weights " + path);
        if (input.peek() != std::char_traits<char>::eof())
            throw std::runtime_error(
                "unexpected data after neural weights " + path);

        weights.clear();
        floatWeights.clear();
        if (halfWeights) {
            weights.reserve(expected + blocks * 2 * 16);
        } else {
            floatWeights.reserve(expected + blocks * 2 * 16);
        }
        uint32_t rawOffset = 0;
        auto addLayer = [&](uint32_t in, uint32_t out, uint32_t flags) {
            Layer layer;
            layer.inChannels = in;
            layer.outChannels = out;
            const uint32_t rawWeight = rawOffset;
            rawOffset += out * in * 9;
            const uint32_t rawBias = rawOffset;
            rawOffset += out;
            // Pack weights as [inChannel][tap][outPadded] and biases as
            // vec4-aligned blocks so the shader can issue vector loads.
            const uint32_t outPadded = (out + 3U) & ~3U;
            const uint32_t outVec = outPadded / 4U;
            const size_t count = static_cast<size_t>(in) * 9U * outPadded;
            if (halfWeights) {
                layer.weightOffset =
                    static_cast<uint32_t>(weights.size() / 4U);
                weights.resize(weights.size() + count,
                    static_cast<uint16_t>(0));
                for (uint32_t o = 0; o < out; ++o) {
                    for (uint32_t i = 0; i < in; ++i) {
                        for (uint32_t k = 0; k < 9; ++k) {
                            const float value =
                                raw[rawWeight + (o * in + i) * 9U + k];
                            const size_t dest =
                                (static_cast<size_t>(layer.weightOffset) +
                                    static_cast<size_t>(i * 9U + k) * outVec +
                                    (o >> 2U)) * 4U + (o & 3U);
                            weights[dest] = floatToHalf(value);
                        }
                    }
                }
                layer.biasOffset =
                    static_cast<uint32_t>(weights.size() / 4U);
                weights.resize(weights.size() + outPadded,
                    static_cast<uint16_t>(0));
                for (uint32_t o = 0; o < out; ++o)
                    weights[static_cast<size_t>(layer.biasOffset) * 4U + o] =
                        floatToHalf(raw[rawBias + o]);
            } else {
                layer.weightOffset =
                    static_cast<uint32_t>(floatWeights.size() / 4U);
                floatWeights.resize(floatWeights.size() + count, 0.0F);
                for (uint32_t o = 0; o < out; ++o) {
                    for (uint32_t i = 0; i < in; ++i) {
                        for (uint32_t k = 0; k < 9; ++k) {
                            const float value =
                                raw[rawWeight + (o * in + i) * 9U + k];
                            const size_t dest =
                                (static_cast<size_t>(layer.weightOffset) +
                                    static_cast<size_t>(i * 9U + k) * outVec +
                                    (o >> 2U)) * 4U + (o & 3U);
                            floatWeights[dest] = value;
                        }
                    }
                }
                layer.biasOffset =
                    static_cast<uint32_t>(floatWeights.size() / 4U);
                floatWeights.resize(floatWeights.size() + outPadded, 0.0F);
                for (uint32_t o = 0; o < out; ++o)
                    floatWeights[
                        static_cast<size_t>(layer.biasOffset) * 4U + o] =
                        raw[rawBias + o];
            }
            layer.flags = flags;
            layers.push_back(layer);
        };
        addLayer(inputChannels, channels, 0U);
        for (uint32_t block = 0; block < blocks; block++) {
            addLayer(channels, channels, kRelu);
            addLayer(channels, channels, kResidual);
        }
        addLayer(channels, outputChannels, 0U);
        if (rawOffset != expected)
            throw std::runtime_error("invalid .ofg layer layout");
    }

    void createLayouts()
    {
        const std::array<vk::DescriptorSetLayoutBinding, 6> prepareBindings{{
            { .binding = 0, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 1, .descriptorType = vk::DescriptorType::eSampler, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 2, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 3, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 4, .descriptorType = vk::DescriptorType::eSampler, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 5, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute }
        }};
        auto prepare = vkutil::createLayout(runtime.dld, *runtime.device,
            { prepareBindings.begin(), prepareBindings.end() },
            sizeof(PreparePush));
        prepareLayout = std::move(prepare.first);
        preparePipelineLayout = std::move(prepare.second);

        const std::array<vk::DescriptorSetLayoutBinding, 5> convBindings{{
            { .binding = 0, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 1, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 2, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 3, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 4, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute }
        }};
        auto conv = vkutil::createLayout(runtime.dld, *runtime.device,
            { convBindings.begin(), convBindings.end() },
            sizeof(ConvPushTile));
        convLayout = std::move(conv.first);
        convPipelineLayout = std::move(conv.second);

        const std::array<vk::DescriptorSetLayoutBinding, 5> shuffleBindings{{
            { .binding = 0, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 1, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 2, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 3, .descriptorType = vk::DescriptorType::eSampler, .descriptorCount = 1,

                .stageFlags = vk::ShaderStageFlagBits::eCompute },
            { .binding = 4, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1,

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
            { .type = vk::DescriptorType::eStorageBuffer,
                .descriptorCount = 32 * frameRingSize },
            { .type = vk::DescriptorType::eSampler,
                .descriptorCount = 3 * frameRingSize },
            { .type = vk::DescriptorType::eSampledImage,
                .descriptorCount = 3 * frameRingSize },
            { .type = vk::DescriptorType::eStorageImage,
                .descriptorCount = frameRingSize }
        }};
        descriptorPool = runtime.device->createDescriptorPoolUnique({
            .maxSets = 7 * frameRingSize,
            .poolSizeCount = static_cast<uint32_t>(sizes.size()),
            .pPoolSizes = sizes.data()
        }, nullptr, runtime.dld);
        std::vector<vk::DescriptorSetLayout> layouts;
        layouts.reserve(7 * frameRingSize);
        for (uint32_t index = 0; index < frameRingSize; ++index) {
            layouts.push_back(*prepareLayout);
            layouts.push_back(*convLayout);
            layouts.push_back(*convLayout);
            layouts.push_back(*convLayout);
            layouts.push_back(*convLayout);
            layouts.push_back(*convLayout);
            layouts.push_back(*shuffleLayout);
        }
        const auto sets = runtime.device->allocateDescriptorSets({
            .descriptorPool = *descriptorPool,
            .descriptorSetCount = static_cast<uint32_t>(layouts.size()),
            .pSetLayouts = layouts.data()
        }, runtime.dld);
        const vk::DescriptorImageInfo samplerInfo{ .sampler = *sampler };
        for (uint32_t index = 0; index < frameRingSize; ++index) {
            Slot& slot = slots[index];
            const size_t base = static_cast<size_t>(index) * 7;
            slot.prepareSet = sets[base + 0];
            slot.convHead = sets[base + 1];
            slot.convBA = sets[base + 2];
            slot.convCA = sets[base + 3];
            slot.convAC = sets[base + 4];
            slot.convAB = sets[base + 5];
            slot.shuffleSet = sets[base + 6];
            const std::array<vk::WriteDescriptorSet, 3> samplerWrites{{
                { .dstSet = slot.prepareSet,
                    .dstBinding = 1,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eSampler,
                    .pImageInfo = &samplerInfo },
                { .dstSet = slot.prepareSet,
                    .dstBinding = 4,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eSampler,
                    .pImageInfo = &samplerInfo },
                { .dstSet = slot.shuffleSet,
                    .dstBinding = 3,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eSampler,
                    .pImageInfo = &samplerInfo }
            }};
            runtime.device->updateDescriptorSets(
                static_cast<uint32_t>(samplerWrites.size()),
                samplerWrites.data(), 0, nullptr, runtime.dld);
        }
    }

    void createPipelines()
    {
        preparePipeline = makePipeline(
            runtime, *preparePipelineLayout, "neural_prepare_tiled");
        convPipeline = makePipeline(runtime, *convPipelineLayout,
            halfWeights ? "neural_conv_tile" : "neural_conv_tile_f32");
        shufflePipeline = makePipeline(
            runtime, *shufflePipelineLayout, "neural_shuffle_tiled");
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
        const size_t bufferChannels =
            std::max<size_t>(channels, outputChannels);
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

        blocksX = (inputExtent.width + 7) / 8;
        blocksY = (inputExtent.height + 7) / 8;
        blockCount = blocksX * blocksY;
        const vk::DeviceSize activeSize =
            static_cast<vk::DeviceSize>(blockCount * 3) * sizeof(uint32_t);
        const auto createMapped = [&](vk::DeviceSize bufferSize,
                                      vk::BufferUsageFlags usage,
                                      vk::UniqueBuffer& buffer,
                                      vk::UniqueDeviceMemory& memory,
                                      void*& mapped,
                                      const char* errorMessage) {
            auto result = vkutil::createBuffer(
                runtime.dld, *runtime.device, runtime.physical,
                usage, nullptr, static_cast<size_t>(bufferSize));
            buffer = std::move(result.first);
            memory = std::move(result.second);
            if (runtime.device->mapMemory(*memory, 0, bufferSize, {}, &mapped,
                    runtime.dld) != vk::Result::eSuccess)
                throw std::runtime_error(errorMessage);
        };
        for (Slot& slot : slots) {
            slot.activeBufferSize = activeSize;
            createMapped(activeSize,
                vk::BufferUsageFlagBits::eStorageBuffer,
                slot.activeBuffer, slot.activeMemory, slot.activeMapped,
                "cannot map neural active block buffer");
            createMapped(3 * sizeof(uint32_t),
                vk::BufferUsageFlagBits::eIndirectBuffer,
                slot.indirectBaseBuffer, slot.indirectBaseMemory,
                slot.indirectBaseMapped,
                "cannot map neural base dispatch buffer");
            createMapped(3 * sizeof(uint32_t),
                vk::BufferUsageFlagBits::eIndirectBuffer,
                slot.indirectHaloBuffer, slot.indirectHaloMemory,
                slot.indirectHaloMapped,
                "cannot map neural halo dispatch buffer");
            createMapped(3 * sizeof(uint32_t),
                vk::BufferUsageFlagBits::eIndirectBuffer,
                slot.indirectExpandedBuffer, slot.indirectExpandedMemory,
                slot.indirectExpandedMapped,
                "cannot map neural expanded dispatch buffer");
        }

        const void* weightData{};
        if (halfWeights) {
            weightBufferSize =
                static_cast<vk::DeviceSize>(weights.size() * sizeof(uint16_t));
            weightData = weights.data();
        } else {
            weightBufferSize = static_cast<vk::DeviceSize>(
                floatWeights.size() * sizeof(float));
            weightData = floatWeights.data();
        }
        auto weightsBuffer = vkutil::createBuffer(runtime.dld, *runtime.device,
            runtime.physical, vk::BufferUsageFlagBits::eStorageBuffer,
            weightData, static_cast<size_t>(weightBufferSize));
        weightBuffer = std::move(weightsBuffer.first);
        weightMemory = std::move(weightsBuffer.second);
    }

    void createOutput()
    {
        for (Slot& slot : slots) {
            slot.outputImage = vkutil::createImage(runtime.dld,
                *runtime.device, outputExtent, vk::Format::eR8G8B8A8Unorm, 1,
                vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eStorage);
            const auto requirements =
                runtime.device->getImageMemoryRequirements(
                    *slot.outputImage, runtime.dld);
            slot.outputMemory = vkutil::allocateMemory(runtime.dld,
                *runtime.device, runtime.physical, requirements.size,
                requirements.memoryTypeBits);
            runtime.device->bindImageMemory(*slot.outputImage,
                *slot.outputMemory, 0, runtime.dld);
            slot.outputView = vkutil::createImageView(runtime.dld,
                *runtime.device, *slot.outputImage,
                vk::Format::eR8G8B8A8Unorm, 1);
            slot.initialized = false;
        }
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
        for (Slot& slot : slots) {
            const vk::DescriptorBufferInfo activeInfo{
                .buffer = *slot.activeBuffer, .offset = 0,
                .range = VK_WHOLE_SIZE
            };
            writeConvSet(runtime, slot.convHead, weightInfo, aInfo, bInfo,
                bInfo, activeInfo);
            writeConvSet(runtime, slot.convBA, weightInfo, bInfo, aInfo,
                aInfo, activeInfo);
            writeConvSet(runtime, slot.convCA, weightInfo, cInfo, aInfo,
                aInfo, activeInfo);
            writeConvSet(runtime, slot.convAC, weightInfo, aInfo, cInfo,
                bInfo, activeInfo);
            writeConvSet(runtime, slot.convAB, weightInfo, aInfo, bInfo,
                cInfo, activeInfo);
            const vk::DescriptorBufferInfo prepareOutput{
                .buffer = *planesA, .offset = 0, .range = VK_WHOLE_SIZE
            };
            const std::array<vk::WriteDescriptorSet, 2> prepareWrites{{
                { .dstSet = slot.prepareSet,
                    .dstBinding = 2,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &prepareOutput },
                { .dstSet = slot.prepareSet,
                    .dstBinding = 5,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &activeInfo }
            }};
            runtime.device->updateDescriptorSets(
                static_cast<uint32_t>(prepareWrites.size()),
                prepareWrites.data(), 0, nullptr, runtime.dld);
            const vk::DescriptorBufferInfo shuffleInput{
                .buffer = *planesA, .offset = 0, .range = VK_WHOLE_SIZE
            };
            const vk::DescriptorImageInfo outputInfo{
                .imageView = *slot.outputView,
                .imageLayout = vk::ImageLayout::eGeneral
            };
            const std::array<vk::WriteDescriptorSet, 3> shuffleWrites{{
                { .dstSet = slot.shuffleSet, .dstBinding = 0,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &shuffleInput },
                { .dstSet = slot.shuffleSet, .dstBinding = 1,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageImage,
                    .pImageInfo = &outputInfo },
                { .dstSet = slot.shuffleSet, .dstBinding = 4,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eStorageBuffer,
                    .pBufferInfo = &activeInfo }
            }};
            runtime.device->updateDescriptorSets(
                static_cast<uint32_t>(shuffleWrites.size()),
                shuffleWrites.data(), 0, nullptr, runtime.dld);
        }
    }

    void updatePrepareImage(uint32_t slotIndex, vk::ImageView input)
    {
        const vk::DescriptorImageInfo inputInfo{
            .imageView = input,
            .imageLayout = runtime.imageReadLayout
        };
        const vk::WriteDescriptorSet write{
            .dstSet = slots[slotIndex].prepareSet,
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eSampledImage,
            .pImageInfo = &inputInfo
        };
        runtime.device->updateDescriptorSets(
            1, &write, 0, nullptr, runtime.dld);
    }

    void updatePrepareBaseline(uint32_t slotIndex, vk::ImageView baseline)
    {
        const vk::DescriptorImageInfo baselineInfo{
            .imageView = baseline,
            .imageLayout = runtime.imageReadLayout
        };
        const vk::WriteDescriptorSet write{
            .dstSet = slots[slotIndex].prepareSet,
            .dstBinding = 3,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eSampledImage,
            .pImageInfo = &baselineInfo
        };
        runtime.device->updateDescriptorSets(
            1, &write, 0, nullptr, runtime.dld);
    }

    void updateShuffleBaseline(uint32_t slotIndex, vk::ImageView baseline)
    {
        const vk::DescriptorImageInfo baselineInfo{
            .imageView = baseline,
            .imageLayout = runtime.imageReadLayout
        };
        const vk::WriteDescriptorSet write{
            .dstSet = slots[slotIndex].shuffleSet,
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
        planesC = {};
        planesCMemory = {};
        planesB = {};
        planesBMemory = {};
        planesA = {};
        planesAMemory = {};
        for (Slot& slot : slots) {
            if (slot.activeMapped && slot.activeMemory)
                runtime.device->unmapMemory(*slot.activeMemory, runtime.dld);
            if (slot.indirectBaseMapped && slot.indirectBaseMemory)
                runtime.device->unmapMemory(
                    *slot.indirectBaseMemory, runtime.dld);
            if (slot.indirectHaloMapped && slot.indirectHaloMemory)
                runtime.device->unmapMemory(
                    *slot.indirectHaloMemory, runtime.dld);
            if (slot.indirectExpandedMapped && slot.indirectExpandedMemory)
                runtime.device->unmapMemory(
                    *slot.indirectExpandedMemory, runtime.dld);
            slot.activeBuffer = {};
            slot.activeMemory = {};
            slot.activeBufferSize = 0;
            slot.activeMapped = nullptr;
            slot.indirectBaseBuffer = {};
            slot.indirectBaseMemory = {};
            slot.indirectBaseMapped = nullptr;
            slot.indirectHaloBuffer = {};
            slot.indirectHaloMemory = {};
            slot.indirectHaloMapped = nullptr;
            slot.indirectExpandedBuffer = {};
            slot.indirectExpandedMemory = {};
            slot.indirectExpandedMapped = nullptr;
            slot.outputView = {};
            slot.outputImage = {};
            slot.outputMemory = {};
            slot.initialized = false;
        }
        blocksX = 0;
        blocksY = 0;
        blockCount = 0;
        weightBuffer = {};
        weightMemory = {};
        currentSlot = 0;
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
            output.width == input.width * scale &&
            output.height == input.height * scale;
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
        std::string& error,
        uint32_t slotIndex = 0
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
        if (slots.empty()) {
            error = "neural tile slots are missing";
            return false;
        }
        const uint32_t slotIndexMod = slotIndex % slots.size();
        currentSlot = slotIndexMod;
        Slot& slot = slots[slotIndexMod];
        const uint32_t tilesX = (inputExtent.width + tileSize - 1) / tileSize;
        const uint32_t tilesY = (inputExtent.height + tileSize - 1) / tileSize;
        const uint32_t count = tilesX * tilesY;
        std::vector<uint8_t> baseMask(blockCount, 0U);
        for (const uint32_t index : selected) {
            if (index >= count) {
                error = "selected tile index is out of range";
                return false;
            }
            const uint32_t tx = index % tilesX;
            const uint32_t ty = index / tilesX;
            const uint32_t x0 = tx * tileSize;
            const uint32_t y0 = ty * tileSize;
            const uint32_t x1 = std::min(inputExtent.width, x0 + tileSize);
            const uint32_t y1 = std::min(inputExtent.height, y0 + tileSize);
            const uint32_t bx0 = x0 / 8;
            const uint32_t by0 = y0 / 8;
            const uint32_t bx1 = std::min(blocksX, (x1 + 7) / 8);
            const uint32_t by1 = std::min(blocksY, (y1 + 7) / 8);
            for (uint32_t by = by0; by < by1; ++by) {
                for (uint32_t bx = bx0; bx < bx1; ++bx) {
                    baseMask[by * blocksX + bx] = 1U;
                }
            }
        }
        // Conv chain depth is head + 2*blocks + tail = 2*blocks + 2; every
        // 3x3 layer adds one low-res pixel of receptive field on each side.
        // Expand in whole 8-pixel blocks to cover that radius.
        // Conv chain depth is head + 2*blocks + tail = 2*blocks + 2. The
        // tail only needs the base blocks; each earlier layer's required
        // receptive field grows by one pixel, i.e. one whole 8-pixel block
        // ring every eight layers. Keep separate base/halo1/halo2 lists so
        // middle layers do not pay for the full head halo.
        const uint32_t haloBlocks = std::max<uint32_t>(
            1U, (2U * blocks + 2U + 7U) / 8U);
        std::vector<uint8_t> haloMask = baseMask;
        std::vector<uint8_t> expandedMask = baseMask;
        std::vector<uint32_t> baseList;
        std::vector<uint32_t> haloList;
        std::vector<uint32_t> expandedList;
        baseList.reserve(blockCount);
        for (uint32_t by = 0; by < blocksY; ++by) {
            for (uint32_t bx = 0; bx < blocksX; ++bx) {
                const uint32_t block = by * blocksX + bx;
                if (!baseMask[block])
                    continue;
                baseList.push_back(block);
                for (int dy = -int(haloBlocks);
                     dy <= int(haloBlocks); ++dy) {
                    for (int dx = -int(haloBlocks);
                         dx <= int(haloBlocks); ++dx) {
                        const int nx = int(bx) + dx;
                        const int ny = int(by) + dy;
                        if (nx < 0 || ny < 0 ||
                            nx >= int(blocksX) || ny >= int(blocksY))
                            continue;
                        expandedMask[uint32_t(ny) * blocksX +
                            uint32_t(nx)] = 1U;
                        if (std::abs(dx) <= 1 && std::abs(dy) <= 1)
                            haloMask[uint32_t(ny) * blocksX +
                                uint32_t(nx)] = 1U;
                    }
                }
            }
        }
        if (baseList.empty()) {
            error = "no selected neural blocks";
            return false;
        }
        for (uint32_t by = 0; by < blocksY; ++by) {
            for (uint32_t bx = 0; bx < blocksX; ++bx) {
                const uint32_t block = by * blocksX + bx;
                if (haloMask[block])
                    haloList.push_back(block);
                if (expandedMask[block])
                    expandedList.push_back(block);
            }
        }
        auto* active = static_cast<uint32_t*>(slot.activeMapped);
        std::memcpy(active, baseList.data(),
            baseList.size() * sizeof(uint32_t));
        std::memcpy(active + blockCount, haloList.data(),
            haloList.size() * sizeof(uint32_t));
        std::memcpy(active + 2U * blockCount, expandedList.data(),
            expandedList.size() * sizeof(uint32_t));
        auto* baseCmd = static_cast<uint32_t*>(slot.indirectBaseMapped);
        baseCmd[0] = static_cast<uint32_t>(baseList.size());
        baseCmd[1] = 1U;
        baseCmd[2] = 1U;
        auto* haloCmd = static_cast<uint32_t*>(slot.indirectHaloMapped);
        haloCmd[0] = static_cast<uint32_t>(haloList.size());
        haloCmd[1] = 1U;
        haloCmd[2] = 1U;
        auto* expandedCmd = static_cast<uint32_t*>(slot.indirectExpandedMapped);
        expandedCmd[0] = static_cast<uint32_t>(expandedList.size());
        expandedCmd[1] = 1U;
        expandedCmd[2] = 1U;
        swapRedBlue = swap;
        updatePrepareImage(slotIndexMod, input);
        updatePrepareBaseline(slotIndexMod, baseline);
        updateShuffleBaseline(slotIndexMod, baseline);

        const vk::MemoryBarrier sharedBarrier{
            .srcAccessMask = vk::AccessFlagBits::eShaderRead |
                vk::AccessFlagBits::eShaderWrite,
            .dstAccessMask = vk::AccessFlagBits::eShaderWrite
        };
        command.pipelineBarrier(
            vk::PipelineStageFlagBits::eComputeShader,
            vk::PipelineStageFlagBits::eComputeShader,
            {}, { sharedBarrier }, {}, {}, runtime.dld);

        const vk::ImageLayout readLayout = runtime.imageReadLayout;
        const bool generalLayout = readLayout == vk::ImageLayout::eGeneral;
        const vk::ImageMemoryBarrier begin{
            .srcAccessMask = slot.initialized
                ? vk::AccessFlags{vk::AccessFlagBits::eShaderRead}
                : vk::AccessFlags{},
            .dstAccessMask = vk::AccessFlagBits::eShaderWrite,
            .oldLayout = slot.initialized
                ? readLayout
                : vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eGeneral,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = *slot.outputImage,
            .subresourceRange = {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .levelCount = 1,
                .layerCount = 1
            }
        };
        command.pipelineBarrier(
            slot.initialized ? (generalLayout
                ? vk::PipelineStageFlags{vk::PipelineStageFlagBits::eComputeShader}
                : vk::PipelineStageFlags{vk::PipelineStageFlagBits::eFragmentShader})
                        : vk::PipelineStageFlags{vk::PipelineStageFlagBits::eTopOfPipe},
            vk::PipelineStageFlagBits::eComputeShader,
            {}, {}, {}, { begin }, runtime.dld);

        PreparePush prepare{
            .width = inputExtent.width,
            .height = inputExtent.height,
            .swapRedBlue = swapRedBlue ? 1U : 0U,
            .easuInput = (residual && inputChannels == 6) ? 1U : 0U,
            .blocksX = blocksX,
            .activeOffset = 2U * blockCount,
            .scale = scale,
            .pad1 = 0
        };
        command.bindPipeline(vk::PipelineBindPoint::eCompute,
            *preparePipeline, runtime.dld);
        command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
            *preparePipelineLayout, 0, { slot.prepareSet }, {}, runtime.dld);
        command.pushConstants(*preparePipelineLayout,
            vk::ShaderStageFlagBits::eCompute, 0, sizeof(prepare), &prepare,
            runtime.dld);
        command.dispatchIndirect(*slot.indirectExpandedBuffer, 0, runtime.dld);

        const size_t layerCount = layers.size();
        auto convLayer = [&](size_t index, vk::DescriptorSet set) {
            const Layer& layer = layers[index];
            bufferBarrier(command);
            const uint32_t layersAfter = static_cast<uint32_t>(
                layerCount - 1U - index);
            const uint32_t halo = (layersAfter + 7U) / 8U;
            uint32_t activeOffset = 0U;
            vk::Buffer dispatchBuffer = *slot.indirectBaseBuffer;
            if (halo >= 2U) {
                activeOffset = 2U * blockCount;
                dispatchBuffer = *slot.indirectExpandedBuffer;
            } else if (halo == 1U) {
                activeOffset = blockCount;
                dispatchBuffer = *slot.indirectHaloBuffer;
            }
            ConvPushTile push{
                .width = inputExtent.width,
                .height = inputExtent.height,
                .inChannels = layer.inChannels,
                .outChannels = layer.outChannels,
                .weightOffset = layer.weightOffset,
                .biasOffset = layer.biasOffset,
                .flags = layer.flags,
                .blocksX = blocksX,
                .activeOffset = activeOffset,
                .pad0 = 0,
                .pad1 = 0,
                .pad2 = 0
            };
            command.bindPipeline(vk::PipelineBindPoint::eCompute,
                *convPipeline, runtime.dld);
            command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                *convPipelineLayout, 0, { set }, {}, runtime.dld);
            command.pushConstants(*convPipelineLayout,
                vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push,
                runtime.dld);
            command.dispatchIndirect(dispatchBuffer, 0, runtime.dld);
        };
        convLayer(0, slot.convHead);
        bool currentB = true;
        size_t layerIndex = 1;
        for (uint32_t block = 0; block < blocks; ++block) {
            convLayer(layerIndex++, currentB ? slot.convBA : slot.convCA);
            convLayer(layerIndex++, currentB ? slot.convAC : slot.convAB);
            currentB = !currentB;
        }
        convLayer(layerIndex, currentB ? slot.convBA : slot.convCA);
        bufferBarrier(command);

        ShufflePush shuffle{
            .width = inputExtent.width,
            .height = inputExtent.height,
            .outWidth = outputExtent.width,
            .outHeight = outputExtent.height,
            .scale = scale,
            .addBaseline = residual ? 1U : 0U,
            .blocksX = blocksX,
            .activeOffset = 0U
        };
        command.bindPipeline(vk::PipelineBindPoint::eCompute,
            *shufflePipeline, runtime.dld);
        command.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
            *shufflePipelineLayout, 0, { slot.shuffleSet }, {}, runtime.dld);
        command.pushConstants(*shufflePipelineLayout,
            vk::ShaderStageFlagBits::eCompute, 0, sizeof(shuffle), &shuffle,
            runtime.dld);
        command.dispatchIndirect(*slot.indirectBaseBuffer, 0, runtime.dld);

        const vk::ImageMemoryBarrier end{
            .srcAccessMask = vk::AccessFlagBits::eShaderWrite,
            .dstAccessMask = vk::AccessFlagBits::eShaderRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = readLayout,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = *slot.outputImage,
            .subresourceRange = {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .levelCount = 1,
                .layerCount = 1
            }
        };
        command.pipelineBarrier(
            vk::PipelineStageFlagBits::eComputeShader,
            generalLayout
                ? vk::PipelineStageFlags{vk::PipelineStageFlagBits::eComputeShader}
                : vk::PipelineStageFlags{vk::PipelineStageFlagBits::eFragmentShader},
            {}, {}, {}, { end }, runtime.dld);
        slot.initialized = true;
        return true;
    }
};

NeuralTileRenderer::NeuralTileRenderer(
    Runtime& runtime,
    const std::string& modelPath,
    uint32_t frameRingSize
)
    : impl_{std::make_unique<Impl>(runtime, modelPath, frameRingSize)}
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
    std::string& error,
    uint32_t slotIndex
)
{
    return impl_->record(
        command, input, extent, selected, baseline, swapRedBlue, error,
        slotIndex);
}

vk::ImageView NeuralTileRenderer::view() const
{
    if (impl_->slots.empty())
        return {};
    const auto& slot = impl_->slots[impl_->currentSlot % impl_->slots.size()];
    return slot.outputView ? *slot.outputView : vk::ImageView{};
}

uint32_t NeuralTileRenderer::currentSlot() const
{
    return impl_->currentSlot;
}

uint32_t NeuralTileRenderer::frameRingSize() const
{
    return impl_->frameRingSize;
}

vk::Extent2D NeuralTileRenderer::outputExtent() const
{
    return impl_->outputExtent;
}

uint32_t NeuralTileRenderer::scale() const
{
    return impl_->scale;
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
