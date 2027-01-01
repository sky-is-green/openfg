/* SPDX-License-Identifier: MIT */

#include "plugin_upscaler.hpp"

#include "openfg/upscaler_plugin.h"
#include "plugin/plugin_registry.hpp"
#include "vkutil/vkutil.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace openfg::scaler {
namespace {

    using InfoFn = const OpenFgUpscalerPluginInfo* (*)(void);
    using CreateFn = void* (*)(const char*, char*, size_t);
    using ProcessFn = int (*)(
        void*, const uint8_t*, uint32_t, uint32_t,
        uint8_t*, uint32_t, uint32_t, uint64_t, char*, size_t);
    using DestroyFn = void (*)(void*);

    std::string jsonEscape(std::string_view text) {
        std::string result;
        result.reserve(text.size() + 8);
        for (const char c : text) {
            switch (c) {
                case '"': result += "\\\""; break;
                case '\\': result += "\\\\"; break;
                case '\n': result += "\\n"; break;
                case '\r': result += "\\r"; break;
                case '\t': result += "\\t"; break;
                default:
                    if (static_cast<unsigned char>(c) < 0x20) {
                        static const char* hex = "0123456789abcdef";
                        result += "\\u00";
                        result.push_back(hex[
                            (static_cast<unsigned char>(c) >> 4) & 0xF]);
                        result.push_back(hex[
                            static_cast<unsigned char>(c) & 0xF]);
                    } else {
                        result.push_back(c);
                    }
            }
        }
        return result;
    }

    std::string optionsJson(const PluginUpscalerOptions& options) {
        std::ostringstream stream;
        stream << "{\"model\":\"" << jsonEscape(options.model)
               << "\",\"gate\":\"" << jsonEscape(options.gate)
               << "\",\"sharpness\":" << options.sharpness
               << ",\"preset\":\"" << jsonEscape(options.preset)
               << "\",\"tile_size\":" << options.tileSize
               << ",\"max_neural_area\":" << options.maxNeuralArea
               << ",\"detail_gain\":" << options.detailGain
               << ",\"neural_sharpen\":" << options.neuralSharpen << "}";
        return stream.str();
    }

    struct PluginLibrary {
        void* handle{};
        InfoFn info{};
        CreateFn create{};
        ProcessFn process{};
        DestroyFn destroy{};
        OpenFgUpscalerPluginInfo metadata{};

        PluginLibrary() = default;
        PluginLibrary(const PluginLibrary&) = delete;
        PluginLibrary& operator=(const PluginLibrary&) = delete;

        ~PluginLibrary() {
            if (handle)
                dlclose(handle);
        }

        bool load(const openfg::plugin::Info& manifest, std::string& error) {
            handle = dlopen(manifest.library.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!handle) {
                const char* message = dlerror();
                error = std::string("cannot load upscaler plugin '") +
                    manifest.id + "': " + (message ? message : "dlopen failed");
                return false;
            }
            const auto symbol = [&](const char* name, auto& target) {
                dlerror();
                void* value = dlsym(handle, name);
                const char* message = dlerror();
                if (message || !value) {
                    error = std::string("upscaler plugin '") + manifest.id +
                        "' is missing symbol " + name;
                    return false;
                }
                std::memcpy(&target, &value, sizeof(target));
                return true;
            };
            if (!symbol("openfg_upscaler_plugin_info", info) ||
                !symbol("openfg_upscaler_plugin_create", create) ||
                !symbol("openfg_upscaler_plugin_process", process) ||
                !symbol("openfg_upscaler_plugin_destroy", destroy))
                return false;
            const OpenFgUpscalerPluginInfo* pointer = info();
            if (!pointer) {
                error = std::string("upscaler plugin '") + manifest.id +
                    "' returned no metadata";
                return false;
            }
            metadata = *pointer;
            if (metadata.abi_version != OPENFG_UPSCALER_PLUGIN_ABI_VERSION) {
                error = std::string("upscaler plugin '") + manifest.id +
                    "' has unsupported ABI version " +
                    std::to_string(metadata.abi_version);
                return false;
            }
            if (metadata.id && *metadata.id &&
                manifest.id != metadata.id) {
                error = std::string("upscaler plugin '") + manifest.id +
                    "' reports a different id '" + metadata.id + "'";
                return false;
            }
            if (metadata.hdr != 0) {
                error = std::string("upscaler plugin '") + manifest.id +
                    "' is HDR-only; the SDR bridge requires hdr = 0";
                return false;
            }
            if (metadata.scale != 0 &&
                (metadata.scale < 2 || metadata.scale > 4)) {
                error = std::string("upscaler plugin '") + manifest.id +
                    "' has invalid scale metadata";
                return false;
            }
            if (manifest.scale != 0 && metadata.scale != 0 &&
                manifest.scale != metadata.scale) {
                error = std::string("upscaler plugin '") + manifest.id +
                    "' scale does not match its manifest";
                return false;
            }
            return true;
        }
    };

    struct PluginUpscaler final : Upscaler {
        Runtime& runtime;
        std::unique_ptr<PluginLibrary> library;
        void* instance{};
        vk::Extent2D inputExtent{};
        vk::Extent2D outputSize{};

        vk::UniqueImage outputImage;
        vk::UniqueDeviceMemory outputMemory;
        vk::UniqueImageView outputView;
        bool outputInitialized{};
        vk::UniqueBuffer staging;
        vk::UniqueDeviceMemory stagingMemory;
        void* stagingMapped{};
        vk::DeviceSize stagingSize{};
        vk::UniqueCommandPool uploadPool;
        vk::UniqueCommandBuffer uploadCommand;
        vk::UniqueFence uploadFence;
        uint64_t frameIndex{};
        std::vector<uint8_t> outputPixels;

        PluginUpscaler(
            Runtime& runtimeValue,
            std::unique_ptr<PluginLibrary> pluginLibrary,
            const std::string& options
        )
            : runtime{runtimeValue},
              library{std::move(pluginLibrary)}
        {
            char error[1024]{};
            instance = library->create(options.c_str(), error, sizeof(error));
            if (!instance) {
                throw std::runtime_error(error[0]
                    ? std::string(error)
                    : "upscaler plugin create failed");
            }
        }

        ~PluginUpscaler() override {
            if (library && instance && library->destroy)
                library->destroy(instance);
            instance = nullptr;
            library.reset();
            if (stagingMapped) {
                runtime.device->unmapMemory(*stagingMemory, runtime.dld);
                stagingMapped = nullptr;
            }
            uploadFence = {};
            uploadCommand = {};
            uploadPool = {};
            staging = {};
            stagingMemory = {};
            outputView = {};
            outputMemory = {};
            outputImage = {};
        }

        void barrier(
            vk::CommandBuffer command,
            vk::Image image,
            vk::ImageLayout oldLayout,
            vk::ImageLayout newLayout,
            vk::AccessFlags srcAccess,
            vk::AccessFlags dstAccess,
            vk::PipelineStageFlags srcStage,
            vk::PipelineStageFlags dstStage
        ) {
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
            command.pipelineBarrier(srcStage, dstStage, {}, {}, {}, { info },
                runtime.dld);
        }

        void destroyOutput() {
            if (stagingMapped) {
                runtime.device->unmapMemory(*stagingMemory, runtime.dld);
                stagingMapped = nullptr;
            }
            outputView = {};
            outputMemory = {};
            outputImage = {};
            outputInitialized = false;
            staging = {};
            stagingMemory = {};
            uploadFence = {};
            uploadCommand = {};
            uploadPool = {};
            outputPixels.clear();
        }

        void createOutput() {
            destroyOutput();
            if (outputSize.width == 0 || outputSize.height == 0)
                return;
            outputImage = vkutil::createImage(
                runtime.dld, *runtime.device, outputSize,
                vk::Format::eR8G8B8A8Unorm, 1,
                vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferDst);
            const auto requirements =
                runtime.device->getImageMemoryRequirements(
                    *outputImage, runtime.dld);
            outputMemory = vkutil::allocateMemory(
                runtime.dld, *runtime.device, runtime.physical,
                requirements.size, requirements.memoryTypeBits);
            runtime.device->bindImageMemory(
                *outputImage, *outputMemory, 0, runtime.dld);
            outputView = vkutil::createImageView(
                runtime.dld, *runtime.device, *outputImage,
                vk::Format::eR8G8B8A8Unorm, 1);

            stagingSize = static_cast<vk::DeviceSize>(
                outputSize.width) * outputSize.height * 4;
            auto [buffer, memory] = vkutil::createBuffer(
                runtime.dld, *runtime.device, runtime.physical,
                vk::BufferUsageFlagBits::eTransferSrc, nullptr,
                static_cast<size_t>(stagingSize));
            staging = std::move(buffer);
            stagingMemory = std::move(memory);
            if (runtime.device->mapMemory(
                    *stagingMemory, 0, stagingSize, {}, &stagingMapped,
                    runtime.dld) != vk::Result::eSuccess)
                throw std::runtime_error("cannot map plugin staging buffer");
            uploadPool = vkutil::createCommandPool(
                runtime.dld, *runtime.device, runtime.queueFamily, true);
            uploadCommand = vkutil::createCommandBuffer(
                runtime.dld, *runtime.device, *uploadPool);
            uploadFence = vkutil::createFence(runtime.dld, *runtime.device);
            outputPixels.resize(
                static_cast<size_t>(outputSize.width) * outputSize.height *
                4);
        }

        void resize(vk::Extent2D input, vk::Extent2D output) override {
            if (input == inputExtent && output == outputSize)
                return;
            if (input.width == 0 || input.height == 0 ||
                output.width == 0 || output.height == 0)
                return;
            runtime.device->waitIdle(runtime.dld);
            inputExtent = input;
            outputSize = output;
            createOutput();
        }

        bool prepare(
            Runtime&,
            const Frame& frame,
            std::string& error
        ) override {
            if (frame.extent != inputExtent) {
                error = "plugin input extent changed";
                return false;
            }
            if (!outputView || outputPixels.empty()) {
                error = "plugin output is not initialized";
                return false;
            }
            if (!frame.image || !frame.view) {
                error = "plugin input image is missing";
                return false;
            }
            const bool supportedFormat =
                frame.format == vk::Format::eR8G8B8A8Unorm ||
                frame.format == vk::Format::eR8G8B8A8Srgb ||
                frame.format == vk::Format::eB8G8R8A8Unorm ||
                frame.format == vk::Format::eB8G8R8A8Srgb;
            if (!supportedFormat) {
                error = "external upscaler plugins require an RGBA8/BGRA8 "
                    "SDR frame";
                return false;
            }
            std::string raw;
            if (!readbackRgba8(runtime, frame.image, frame.extent,
                    runtime.imageReadLayout, raw, error,
                    frame.gateSemaphore, frame.gateValue))
                return false;
            const bool bgr = frame.format == vk::Format::eB8G8R8A8Unorm ||
                frame.format == vk::Format::eB8G8R8A8Srgb;
            if (bgr) {
                for (size_t i = 0; i + 3 < raw.size(); i += 4) {
                    std::swap(raw[i], raw[i + 2]);
                    raw[i + 3] = static_cast<char>(0xFF);
                }
            }
            char pluginError[1024]{};
            const int result = library->process(
                instance,
                reinterpret_cast<const uint8_t*>(raw.data()),
                frame.extent.width, frame.extent.height,
                outputPixels.data(),
                outputSize.width, outputSize.height,
                frameIndex++, pluginError, sizeof(pluginError));
            if (result != 0) {
                error = pluginError[0]
                    ? std::string(pluginError)
                    : "upscaler plugin process failed";
                return false;
            }
            std::copy(outputPixels.begin(), outputPixels.end(),
                static_cast<uint8_t*>(stagingMapped));

            const vk::ImageLayout outputLayout = runtime.imageReadLayout;
            const bool generalLayout =
                outputLayout == vk::ImageLayout::eGeneral;
            uploadCommand->reset({}, runtime.dld);
            uploadCommand->begin(
                { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
                runtime.dld);
            barrier(*uploadCommand, *outputImage,
                outputInitialized
                    ? outputLayout
                    : vk::ImageLayout::eUndefined,
                vk::ImageLayout::eTransferDstOptimal,
                outputInitialized
                    ? vk::AccessFlags{vk::AccessFlagBits::eShaderRead}
                    : vk::AccessFlags{},
                vk::AccessFlagBits::eTransferWrite,
                outputInitialized
                    ? (generalLayout
                        ? vk::PipelineStageFlagBits::eComputeShader |
                              vk::PipelineStageFlagBits::eFragmentShader
                        : vk::PipelineStageFlags{
                              vk::PipelineStageFlagBits::eFragmentShader})
                    : vk::PipelineStageFlags{
                          vk::PipelineStageFlagBits::eTopOfPipe},
                vk::PipelineStageFlagBits::eTransfer);
            const vk::BufferImageCopy copy{
                .imageSubresource = {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .mipLevel = 0,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                },
                .imageExtent = {
                    outputSize.width,
                    outputSize.height,
                    1
                }
            };
            uploadCommand->copyBufferToImage(*staging, *outputImage,
                vk::ImageLayout::eTransferDstOptimal, { copy }, runtime.dld);
            barrier(*uploadCommand, *outputImage,
                vk::ImageLayout::eTransferDstOptimal,
                outputLayout,
                vk::AccessFlagBits::eTransferWrite,
                vk::AccessFlagBits::eShaderRead,
                vk::PipelineStageFlagBits::eTransfer,
                generalLayout
                    ? vk::PipelineStageFlagBits::eComputeShader |
                          vk::PipelineStageFlagBits::eFragmentShader
                    : vk::PipelineStageFlags{
                          vk::PipelineStageFlagBits::eFragmentShader});
            outputInitialized = true;
            uploadCommand->end(runtime.dld);
            runtime.device->resetFences(*uploadFence, runtime.dld);
            runtime.queue.submit({{
                .commandBufferCount = 1,
                .pCommandBuffers = &*uploadCommand
            }}, *uploadFence, runtime.dld);
            if (runtime.device->waitForFences(
                    *uploadFence, true, UINT64_MAX, runtime.dld) !=
                vk::Result::eSuccess) {
                error = "plugin upload fence wait failed";
                return false;
            }
            return true;
        }

        void record(
            vk::CommandBuffer,
            vk::ImageView,
            vk::Extent2D
        ) override {}

        vk::ImageView view() const override {
            return outputView ? *outputView : vk::ImageView{};
        }

        vk::Image image() const override {
            return outputImage ? *outputImage : vk::Image{};
        }

        vk::Extent2D outputExtent() const override { return outputSize; }
    };

} // namespace

std::unique_ptr<Upscaler> createPluginUpscaler(
    Runtime& runtime,
    const std::string& pluginId,
    const PluginUpscalerOptions& options,
    std::string& error
) {
    error.clear();
    openfg::plugin::Info manifest;
    if (!openfg::plugin::findPlugin(
            openfg::plugin::Kind::Upscaler, pluginId, manifest, error))
        return nullptr;
    auto library = std::make_unique<PluginLibrary>();
    if (!library->load(manifest, error))
        return nullptr;
    try {
        return std::make_unique<PluginUpscaler>(
            runtime, std::move(library), optionsJson(options));
    } catch (const std::exception& exception) {
        error = exception.what();
        return nullptr;
    }
}

} // namespace openfg::scaler
