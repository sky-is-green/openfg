/* SPDX-License-Identifier: MIT */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

/* C ABI used by the patched Gamescope compositor. All functions are called
 * from the compositor thread; the caller keeps the VkInstance, physical
 * device, logical device and queue alive for the lifetime of the upscaler. */
typedef struct OpenfgGamescopeUpscaler OpenfgGamescopeUpscaler;

typedef struct OpenfgGamescopeGpu {
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkDevice device;
    VkQueue queue;
    uint32_t queue_family;
    uint32_t shader_float16;
    uint32_t storage_buffer_16bit;
    uint32_t timeline_semaphore;
} OpenfgGamescopeGpu;

typedef struct OpenfgGamescopeOptions {
    const char* model_path;
    const char* gate_path;
    const char* preset;
    float sharpness;
    float tile_budget;
    float max_neural_area;
    float detail_gain;
    float neural_sharpen;
    float flicker_weight;
    float motion_threshold;
    float heavy_pan_speed;
    uint32_t heavy_pan_frames;
    uint32_t settle_frames;
    float activity_ms;
    uint32_t tile_size;
    uint32_t debug_tiles;
    const char* debug_csv;
    const char* debug_motion_csv;
    const char* debug_fine_csv;
} OpenfgGamescopeOptions;

OpenfgGamescopeUpscaler* openfg_gamescope_create(
    const OpenfgGamescopeGpu* gpu,
    const OpenfgGamescopeOptions* options,
    char* error_buffer,
    size_t error_buffer_size);

void openfg_gamescope_destroy(OpenfgGamescopeUpscaler* upscaler);

/* Model output scale (2, 3 or 4). The hybrid upscaler only supports exact
 * integer scales; other output ratios fall back in the compositor. */
uint32_t openfg_gamescope_scale(OpenfgGamescopeUpscaler* upscaler);

/* Run the gate/selection stage for one input frame. The input view and image
 * stay in VK_IMAGE_LAYOUT_GENERAL. wait_semaphore/wait_value are optional
 * timeline dependencies (the compositor's acquire point). */
int openfg_gamescope_prepare(
    OpenfgGamescopeUpscaler* upscaler,
    VkImageView input_view,
    uint32_t width,
    uint32_t height,
    VkFormat format,
    VkSemaphore wait_semaphore,
    uint64_t wait_value,
    uint64_t timestamp_ns,
    char* error_buffer,
    size_t error_buffer_size);

/* Record the EASU/RCAS baseline and selective neural composite into the
 * compositor's command buffer. The output image is left in
 * VK_IMAGE_LAYOUT_GENERAL for the compositor's composite shader. */
int openfg_gamescope_record(
    OpenfgGamescopeUpscaler* upscaler,
    VkCommandBuffer command_buffer,
    VkImageView input_view,
    uint32_t width,
    uint32_t height,
    char* error_buffer,
    size_t error_buffer_size);

VkImage openfg_gamescope_output_image(OpenfgGamescopeUpscaler* upscaler);
VkImageView openfg_gamescope_output_view(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_output_width(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_output_height(OpenfgGamescopeUpscaler* upscaler);
int openfg_gamescope_hybrid_active(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_selected_tiles(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_moving_tiles(OpenfgGamescopeUpscaler* upscaler);
const char* openfg_gamescope_fallback_reason(OpenfgGamescopeUpscaler* upscaler);

#ifdef __cplusplus
}
#endif
