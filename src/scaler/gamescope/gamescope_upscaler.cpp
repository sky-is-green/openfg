/* SPDX-License-Identifier: MIT */

#include "openfg/gamescope_upscaler.h"

#include "scaler/upscale/easu.hpp"
#include "scaler/upscale/hybrid.hpp"
#include "scaler/upscale/neural.hpp"
#include "scaler/upscale/plugin_upscaler.hpp"
#include "scaler/vulkan.hpp"

#include <algorithm>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

void setError(char* buffer, size_t size, const std::string& message)
{
    if (!buffer || size == 0)
        return;
    const size_t length = std::min(message.size(), size - 1);
    std::memcpy(buffer, message.data(), length);
    buffer[length] = '\0';
}

} // namespace

struct OpenfgGamescopeUpscaler {
    std::unique_ptr<openfg::scaler::Runtime> runtime;
    std::unique_ptr<openfg::scaler::Upscaler> upscaler;
    openfg::scaler::HybridUpscaler* hybrid{};
    openfg::scaler::NeuralUpscaler* neural{};
    uint32_t mode{OPENFG_GAMESCOPE_MODE_HYBRID};
};

extern "C" uint32_t openfg_gamescope_abi_version(void)
{
    return OPENFG_GAMESCOPE_ABI_VERSION;
}

extern "C" OpenfgGamescopeUpscaler* openfg_gamescope_create(
    const OpenfgGamescopeGpu* gpu,
    const OpenfgGamescopeOptions* options,
    char* error_buffer,
    size_t error_buffer_size)
{
    try {
        if (!gpu || !options) {
            setError(error_buffer, error_buffer_size,
                "OpenFG upscaler options are missing");
            return nullptr;
        }

        uint32_t mode = options->mode;
        if (options->baseline_only != 0 &&
            mode == OPENFG_GAMESCOPE_MODE_HYBRID)
            mode = OPENFG_GAMESCOPE_MODE_BASELINE;
        if (mode > OPENFG_GAMESCOPE_MODE_PLUGIN) {
            setError(error_buffer, error_buffer_size,
                "unsupported OpenFG Gamescope mode " +
                std::to_string(mode));
            return nullptr;
        }
        const bool baselineMode = mode == OPENFG_GAMESCOPE_MODE_BASELINE;
        const bool hybridMode = mode == OPENFG_GAMESCOPE_MODE_HYBRID;
        const bool neuralMode = mode == OPENFG_GAMESCOPE_MODE_NEURAL;
        const bool pluginMode = mode == OPENFG_GAMESCOPE_MODE_PLUGIN;
        if (hybridMode &&
            (!options->model_path || !*options->model_path ||
             !options->gate_path || !*options->gate_path)) {
            setError(error_buffer, error_buffer_size,
                "OpenFG hybrid upscaler needs a model path and gate path");
            return nullptr;
        }
        if (neuralMode &&
            (!options->model_path || !*options->model_path)) {
            setError(error_buffer, error_buffer_size,
                "OpenFG full-frame neural upscaler needs a model path");
            return nullptr;
        }
        if (pluginMode &&
            (!options->plugin_id || !*options->plugin_id)) {
            setError(error_buffer, error_buffer_size,
                "OpenFG plugin upscaler needs a plugin id");
            return nullptr;
        }

        openfg::scaler::BorrowedDevice borrowed{};
        borrowed.instance = vk::Instance(gpu->instance);
        borrowed.physical = vk::PhysicalDevice(gpu->physical_device);
        borrowed.device = vk::Device(gpu->device);
        borrowed.queue = vk::Queue(gpu->queue);
        borrowed.queueFamily = gpu->queue_family;
        borrowed.computeQueue = borrowed.queue;
        borrowed.computeQueueFamily = gpu->queue_family;
        borrowed.asyncCompute = false;
        borrowed.shaderFloat16 =
            gpu->shader_float16 != 0 && gpu->storage_buffer_16bit != 0;
        borrowed.storage16 = gpu->storage_buffer_16bit != 0;
        borrowed.timelineSemaphore = gpu->timeline_semaphore != 0;
        borrowed.generalImageLayout = true;

        auto result = std::make_unique<OpenfgGamescopeUpscaler>();
        result->runtime =
            openfg::scaler::createBorrowedRuntime(borrowed);
        result->mode = mode;

        const float sharpness = options->sharpness >= 0.0F
            ? std::min(options->sharpness, 20.0F) : 4.0F;
        const uint32_t ringSize = std::min<uint32_t>(8,
            std::max<uint32_t>(1,
                options->frame_ring_size ? options->frame_ring_size : 1U));
        const std::string preset = options->preset ? options->preset : "";
        const uint32_t tileSize = options->tile_size >= 8
            ? options->tile_size : 16;
        const float maxNeuralArea = options->max_neural_area > 0.0F
            ? std::min(options->max_neural_area, 1.0F) : 0.06F;
        const float detailGain = options->detail_gain > 0.0F
            ? std::min(options->detail_gain, 4.0F) : 1.0F;

        if (baselineMode) {
            const bool sharpening = options->sharpening != 0;
            // Use a small placeholder extent until the first real frame;
            // resize() sets the requested output ratio on prepare().
            result->upscaler =
                std::make_unique<openfg::scaler::EasuUpscaler>(
                    *result->runtime, vk::Extent2D{2, 2},
                    vk::Extent2D{2, 2}, sharpening, sharpness, ringSize);
            return result.release();
        }

        if (neuralMode) {
            result->upscaler =
                std::make_unique<openfg::scaler::NeuralUpscaler>(
                    *result->runtime, options->model_path);
            result->neural =
                static_cast<openfg::scaler::NeuralUpscaler*>(
                    result->upscaler.get());
            return result.release();
        }

        if (pluginMode) {
            openfg::scaler::PluginUpscalerOptions pluginOptions;
            pluginOptions.model =
                options->model_path ? options->model_path : "";
            pluginOptions.gate =
                options->gate_path ? options->gate_path : "";
            pluginOptions.sharpness = sharpness;
            pluginOptions.preset = preset.empty() ? "balanced" : preset;
            pluginOptions.tileSize = tileSize;
            pluginOptions.maxNeuralArea = maxNeuralArea;
            pluginOptions.detailGain = detailGain;
            pluginOptions.neuralSharpen = options->neural_sharpen >= 0.0F
                ? std::min(options->neural_sharpen, 4.0F) : 0.0F;
            std::string error;
            result->upscaler =
                openfg::scaler::createPluginUpscaler(
                    *result->runtime, options->plugin_id,
                    pluginOptions, error);
            if (!result->upscaler)
                throw std::runtime_error(
                    error.empty() ? "OpenFG plugin create failed" : error);
            return result.release();
        }

        openfg::scaler::HybridOptions hybridOptions;
        hybridOptions.sharpening = true;
        hybridOptions.sharpness = sharpness;
        hybridOptions.modelPath = options->model_path;
        hybridOptions.gatePath = options->gate_path;
        hybridOptions.selector.budget = options->tile_budget > 0.0F
            ? options->tile_budget
            : (preset == "quality" ? 0.50F
               : preset == "low-cost" ? 0.25F : 0.40F);
        hybridOptions.selector.motionMin =
            options->motion_threshold > 0.0F
                ? options->motion_threshold : 0.005F;
        hybridOptions.maxNeuralArea = maxNeuralArea;
        hybridOptions.detailGain = detailGain;
        hybridOptions.neuralSharpen = options->neural_sharpen;
        hybridOptions.flickerWeight = options->flicker_weight;
        hybridOptions.heavyPanSpeed = options->heavy_pan_speed > 0.0F
            ? options->heavy_pan_speed : 4.5F;
        hybridOptions.heavyPanFrames = options->heavy_pan_frames;
        hybridOptions.settleFrames = options->settle_frames;
        hybridOptions.activityMs = options->activity_ms > 0.0F
            ? options->activity_ms : 120.0F;
        hybridOptions.tileSize = tileSize;
        hybridOptions.asyncPrepare = false;
        hybridOptions.frameRingSize = ringSize;
        hybridOptions.deferredGate = options->deferred_gate != 0;
        hybridOptions.debugTiles = options->debug_tiles != 0;
        if (options->debug_csv)
            hybridOptions.debugCsvPath = options->debug_csv;
        if (options->debug_motion_csv)
            hybridOptions.debugMotionCsvPath = options->debug_motion_csv;
        if (options->debug_fine_csv)
            hybridOptions.debugFineCsvPath = options->debug_fine_csv;

        // Use a tiny placeholder until the first real frame; resize() below
        // sets the requested output extent on prepare().
        result->upscaler =
            std::make_unique<openfg::scaler::HybridUpscaler>(
                *result->runtime, vk::Extent2D{2, 2},
                vk::Extent2D{2, 2}, std::move(hybridOptions));
        result->hybrid =
            static_cast<openfg::scaler::HybridUpscaler*>(
                result->upscaler.get());
        return result.release();
    } catch (const std::exception& exception) {
        setError(error_buffer, error_buffer_size, exception.what());
        return nullptr;
    } catch (...) {
        setError(error_buffer, error_buffer_size,
            "unknown error creating OpenFG upscaler");
        return nullptr;
    }
}

extern "C" void openfg_gamescope_destroy(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler)
        return;
    try {
        upscaler->upscaler.reset();
        upscaler->runtime.reset();
    } catch (...) {
    }
    delete upscaler;
}

extern "C" uint32_t openfg_gamescope_scale(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return 0;
    if (upscaler->mode == OPENFG_GAMESCOPE_MODE_BASELINE ||
        upscaler->mode == OPENFG_GAMESCOPE_MODE_PLUGIN)
        return 0;
    if (upscaler->hybrid)
        return upscaler->hybrid->scale();
    if (upscaler->neural)
        return upscaler->neural->scale();
    return 0;
}

extern "C" int openfg_gamescope_prepare(
    OpenfgGamescopeUpscaler* upscaler,
    VkImageView input_view,
    VkImage input_image,
    uint32_t input_width,
    uint32_t input_height,
    uint32_t output_width,
    uint32_t output_height,
    VkFormat format,
    VkSemaphore wait_semaphore,
    uint64_t wait_value,
    uint32_t gate_complete,
    uint32_t record_gate,
    uint64_t timestamp_ns,
    char* error_buffer,
    size_t error_buffer_size)
{
    try {
        if (!upscaler || !upscaler->upscaler)
            throw std::runtime_error("OpenFG upscaler is not initialized");
        if (!input_view || input_width == 0 || input_height == 0 ||
            output_width == 0 || output_height == 0)
            throw std::runtime_error("OpenFG upscaler input is invalid");
        if (upscaler->mode == OPENFG_GAMESCOPE_MODE_PLUGIN &&
            !input_image)
            throw std::runtime_error(
                "OpenFG plugin upscaler needs an input image");
        const vk::Extent2D inputExtent{input_width, input_height};
        const vk::Extent2D outputExtent{output_width, output_height};
        upscaler->upscaler->resize(inputExtent, outputExtent);
        openfg::scaler::Frame frame{};
        frame.image = vk::Image(input_image);
        frame.view = vk::ImageView(input_view);
        frame.extent = inputExtent;
        frame.format = vk::Format(format);
        frame.timestampNs = timestamp_ns;
        frame.gateComplete = gate_complete != 0;
        frame.recordGate = record_gate != 0;
        if (wait_semaphore && wait_value != 0) {
            frame.gateSemaphore = vk::Semaphore(wait_semaphore);
            frame.gateValue = wait_value;
        }
        std::string error;
        if (!upscaler->upscaler->prepare(*upscaler->runtime, frame, error)) {
            setError(error_buffer, error_buffer_size, error);
            return 0;
        }
        return 1;
    } catch (const std::exception& exception) {
        setError(error_buffer, error_buffer_size, exception.what());
        return 0;
    } catch (...) {
        setError(error_buffer, error_buffer_size,
            "unknown error preparing OpenFG upscaler");
        return 0;
    }
}

extern "C" int openfg_gamescope_record(
    OpenfgGamescopeUpscaler* upscaler,
    VkCommandBuffer command_buffer,
    VkImageView input_view,
    uint32_t input_width,
    uint32_t input_height,
    char* error_buffer,
    size_t error_buffer_size)
{
    try {
        if (!upscaler || !upscaler->upscaler)
            throw std::runtime_error("OpenFG upscaler is not initialized");
        if (!command_buffer || !input_view)
            throw std::runtime_error(
                "OpenFG upscaler command buffer is invalid");
        upscaler->upscaler->record(
            vk::CommandBuffer(command_buffer),
            vk::ImageView(input_view),
            vk::Extent2D{input_width, input_height});
        return 1;
    } catch (const std::exception& exception) {
        setError(error_buffer, error_buffer_size, exception.what());
        return 0;
    } catch (...) {
        setError(error_buffer, error_buffer_size,
            "unknown error recording OpenFG upscaler");
        return 0;
    }
}

extern "C" VkImage openfg_gamescope_output_image(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return VK_NULL_HANDLE;
    try {
        return static_cast<VkImage>(upscaler->upscaler->image());
    } catch (...) {
    }
    return VK_NULL_HANDLE;
}

extern "C" VkImageView openfg_gamescope_output_view(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return VK_NULL_HANDLE;
    try {
        return static_cast<VkImageView>(upscaler->upscaler->view());
    } catch (...) {
    }
    return VK_NULL_HANDLE;
}

extern "C" VkFormat openfg_gamescope_output_format(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return VK_FORMAT_UNDEFINED;
    if (upscaler->mode == OPENFG_GAMESCOPE_MODE_BASELINE ||
        upscaler->mode == OPENFG_GAMESCOPE_MODE_HYBRID)
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    return VK_FORMAT_R8G8B8A8_UNORM;
}

extern "C" uint32_t openfg_gamescope_output_width(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return 0;
    return upscaler->upscaler->outputExtent().width;
}

extern "C" uint32_t openfg_gamescope_output_height(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return 0;
    return upscaler->upscaler->outputExtent().height;
}

extern "C" uint32_t openfg_gamescope_frame_ring_size(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return 1;
    if (upscaler->mode == OPENFG_GAMESCOPE_MODE_BASELINE) {
        if (const auto* baseline =
                dynamic_cast<openfg::scaler::EasuUpscaler*>(
                    upscaler->upscaler.get()))
            return baseline->frameRingSize();
        return 1;
    }
    if (upscaler->hybrid)
        return upscaler->hybrid->frameRingSize();
    return 1;
}

extern "C" uint32_t openfg_gamescope_next_frame_slot(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return 0;
    if (upscaler->mode == OPENFG_GAMESCOPE_MODE_BASELINE) {
        if (const auto* baseline =
                dynamic_cast<openfg::scaler::EasuUpscaler*>(
                    upscaler->upscaler.get()))
            return baseline->nextSlot();
        return 0;
    }
    if (upscaler->hybrid)
        return upscaler->hybrid->nextFrameSlot();
    return 0;
}

extern "C" uint32_t openfg_gamescope_current_frame_slot(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return 0;
    if (upscaler->mode == OPENFG_GAMESCOPE_MODE_BASELINE) {
        if (const auto* baseline =
                dynamic_cast<openfg::scaler::EasuUpscaler*>(
                    upscaler->upscaler.get()))
            return baseline->currentSlot();
        return 0;
    }
    if (upscaler->hybrid)
        return upscaler->hybrid->currentFrameSlot();
    return 0;
}

extern "C" uint32_t openfg_gamescope_gate_status(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->hybrid ||
        !upscaler->hybrid->deferredGate())
        return 0;
    uint32_t status = 0;
    if (upscaler->hybrid->gateConsumed())
        status |= 1U;
    if (upscaler->hybrid->gateWillRecord())
        status |= 2U;
    return status;
}

extern "C" int openfg_gamescope_hybrid_active(
    OpenfgGamescopeUpscaler* upscaler)
{
    return upscaler && upscaler->hybrid &&
        upscaler->hybrid->hybridActive() ? 1 : 0;
}

extern "C" uint32_t openfg_gamescope_selected_tiles(
    OpenfgGamescopeUpscaler* upscaler)
{
    return upscaler && upscaler->hybrid
        ? upscaler->hybrid->selectedTiles() : 0;
}

extern "C" uint32_t openfg_gamescope_moving_tiles(
    OpenfgGamescopeUpscaler* upscaler)
{
    return upscaler && upscaler->hybrid
        ? upscaler->hybrid->movingTiles() : 0;
}

extern "C" const char* openfg_gamescope_fallback_reason(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler || !upscaler->upscaler)
        return "not initialized";
    if (upscaler->mode == OPENFG_GAMESCOPE_MODE_BASELINE)
        return "EASU/RCAS baseline";
    if (upscaler->mode == OPENFG_GAMESCOPE_MODE_NEURAL)
        return "full-frame neural";
    if (upscaler->mode == OPENFG_GAMESCOPE_MODE_PLUGIN)
        return "external plugin";
    return upscaler->hybrid
        ? upscaler->hybrid->fallbackReason() : "not initialized";
}
