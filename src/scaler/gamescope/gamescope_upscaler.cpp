/* SPDX-License-Identifier: MIT */

#include "openfg/gamescope_upscaler.h"

#include "scaler/upscale/easu.hpp"
#include "scaler/upscale/hybrid.hpp"
#include "scaler/vulkan.hpp"

#include <algorithm>
#include <cstring>
#include <exception>
#include <memory>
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
    std::unique_ptr<openfg::scaler::HybridUpscaler> upscaler;
    std::unique_ptr<openfg::scaler::EasuUpscaler> baseline;
};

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
        const bool baselineOnly = options->baseline_only != 0;
        if (!baselineOnly &&
            (!options->model_path || !*options->model_path ||
             !options->gate_path || !*options->gate_path)) {
            setError(error_buffer, error_buffer_size,
                "OpenFG upscaler needs a model path and gate path");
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
        const float sharpness = options->sharpness >= 0.0F
            ? std::min(options->sharpness, 20.0F) : 4.0F;

        if (baselineOnly) {
            const bool sharpening = options->baseline_only != 0
                ? options->sharpening != 0
                : true;
            // Use a small placeholder extent until the first real frame;
            // resize() sets the requested output ratio on prepare().
            result->baseline =
                std::make_unique<openfg::scaler::EasuUpscaler>(
                    *result->runtime, vk::Extent2D{2, 2},
                    vk::Extent2D{2, 2}, sharpening, sharpness);
            return result.release();
        }

        openfg::scaler::HybridOptions hybridOptions;
        hybridOptions.sharpening = true;
        hybridOptions.sharpness = sharpness;
        hybridOptions.modelPath = options->model_path;
        hybridOptions.gatePath = options->gate_path;
        const std::string preset = options->preset ? options->preset : "";
        hybridOptions.selector.budget = options->tile_budget > 0.0F
            ? options->tile_budget
            : (preset == "quality" ? 0.50F
               : preset == "low-cost" ? 0.25F : 0.40F);
        hybridOptions.selector.motionMin =
            options->motion_threshold > 0.0F
                ? options->motion_threshold : 0.005F;
        hybridOptions.maxNeuralArea = options->max_neural_area > 0.0F
            ? options->max_neural_area : 0.06F;
        hybridOptions.detailGain = options->detail_gain > 0.0F
            ? options->detail_gain : 1.0F;
        hybridOptions.neuralSharpen = options->neural_sharpen;
        hybridOptions.flickerWeight = options->flicker_weight;
        hybridOptions.heavyPanSpeed = options->heavy_pan_speed > 0.0F
            ? options->heavy_pan_speed : 4.5F;
        hybridOptions.heavyPanFrames = options->heavy_pan_frames;
        hybridOptions.settleFrames = options->settle_frames;
        hybridOptions.activityMs = options->activity_ms > 0.0F
            ? options->activity_ms : 120.0F;
        hybridOptions.tileSize = options->tile_size >= 8
            ? options->tile_size : 16;
        hybridOptions.asyncPrepare = false;
        hybridOptions.debugTiles = options->debug_tiles != 0;
        if (options->debug_csv)
            hybridOptions.debugCsvPath = options->debug_csv;
        if (options->debug_motion_csv)
            hybridOptions.debugMotionCsvPath = options->debug_motion_csv;
        if (options->debug_fine_csv)
            hybridOptions.debugFineCsvPath = options->debug_fine_csv;

        // Use a tiny placeholder until the first real frame; resize() below
        // sets the requested output extent on prepare().
        result->upscaler = std::make_unique<openfg::scaler::HybridUpscaler>(
            *result->runtime, vk::Extent2D{2, 2}, vk::Extent2D{2, 2},
            std::move(hybridOptions));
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
        upscaler->baseline.reset();
        upscaler->runtime.reset();
    } catch (...) {
    }
    delete upscaler;
}

extern "C" uint32_t openfg_gamescope_scale(
    OpenfgGamescopeUpscaler* upscaler)
{
    return upscaler && upscaler->upscaler ? upscaler->upscaler->scale() : 0;
}

extern "C" int openfg_gamescope_prepare(
    OpenfgGamescopeUpscaler* upscaler,
    VkImageView input_view,
    uint32_t input_width,
    uint32_t input_height,
    uint32_t output_width,
    uint32_t output_height,
    VkFormat format,
    VkSemaphore wait_semaphore,
    uint64_t wait_value,
    uint64_t timestamp_ns,
    char* error_buffer,
    size_t error_buffer_size)
{
    try {
        if (!upscaler || (!upscaler->upscaler && !upscaler->baseline))
            throw std::runtime_error("OpenFG upscaler is not initialized");
        if (!input_view || input_width == 0 || input_height == 0 ||
            output_width == 0 || output_height == 0)
            throw std::runtime_error("OpenFG upscaler input is invalid");
        const vk::Extent2D inputExtent{input_width, input_height};
        const vk::Extent2D outputExtent{output_width, output_height};
        if (upscaler->baseline) {
            upscaler->baseline->resize(inputExtent, outputExtent);
            return 1;
        }
        upscaler->upscaler->resize(inputExtent, outputExtent);
        openfg::scaler::Frame frame{};
        frame.view = vk::ImageView(input_view);
        frame.extent = inputExtent;
        frame.format = vk::Format(format);
        frame.timestampNs = timestamp_ns;
        if (wait_semaphore && wait_value != 0) {
            frame.gateSemaphore = vk::Semaphore(wait_semaphore);
            frame.gateValue = wait_value;
        }
        std::string error;
        if (!upscaler->upscaler->prepare(
                *upscaler->runtime, frame, error)) {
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
        if (!upscaler || (!upscaler->upscaler && !upscaler->baseline))
            throw std::runtime_error("OpenFG upscaler is not initialized");
        if (!command_buffer || !input_view)
            throw std::runtime_error("OpenFG upscaler command buffer is invalid");
        if (upscaler->baseline) {
            upscaler->baseline->record(
                vk::CommandBuffer(command_buffer),
                vk::ImageView(input_view),
                vk::Extent2D{input_width, input_height});
            return 1;
        }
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
    if (!upscaler)
        return VK_NULL_HANDLE;
    try {
        if (upscaler->baseline)
            return static_cast<VkImage>(upscaler->baseline->image());
        if (upscaler->upscaler)
            return static_cast<VkImage>(upscaler->upscaler->image());
    } catch (...) {
    }
    return VK_NULL_HANDLE;
}

extern "C" VkImageView openfg_gamescope_output_view(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler)
        return VK_NULL_HANDLE;
    try {
        if (upscaler->baseline)
            return static_cast<VkImageView>(upscaler->baseline->view());
        if (upscaler->upscaler)
            return static_cast<VkImageView>(upscaler->upscaler->view());
    } catch (...) {
    }
    return VK_NULL_HANDLE;
}

extern "C" uint32_t openfg_gamescope_output_width(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler)
        return 0;
    if (upscaler->baseline)
        return upscaler->baseline->outputExtent().width;
    return upscaler->upscaler
        ? upscaler->upscaler->outputExtent().width : 0;
}

extern "C" uint32_t openfg_gamescope_output_height(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler)
        return 0;
    if (upscaler->baseline)
        return upscaler->baseline->outputExtent().height;
    return upscaler->upscaler
        ? upscaler->upscaler->outputExtent().height : 0;
}

extern "C" int openfg_gamescope_hybrid_active(
    OpenfgGamescopeUpscaler* upscaler)
{
    return upscaler && upscaler->upscaler &&
        upscaler->upscaler->hybridActive() ? 1 : 0;
}

extern "C" uint32_t openfg_gamescope_selected_tiles(
    OpenfgGamescopeUpscaler* upscaler)
{
    return upscaler && upscaler->upscaler
        ? upscaler->upscaler->selectedTiles() : 0;
}

extern "C" uint32_t openfg_gamescope_moving_tiles(
    OpenfgGamescopeUpscaler* upscaler)
{
    return upscaler && upscaler->upscaler
        ? upscaler->upscaler->movingTiles() : 0;
}

extern "C" const char* openfg_gamescope_fallback_reason(
    OpenfgGamescopeUpscaler* upscaler)
{
    if (!upscaler)
        return "not initialized";
    if (upscaler->baseline)
        return "EASU/RCAS baseline";
    return upscaler->upscaler
        ? upscaler->upscaler->fallbackReason() : "not initialized";
}
