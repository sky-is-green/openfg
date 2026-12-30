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
#define OPENFG_GAMESCOPE_ABI_VERSION 3u

typedef struct OpenfgGamescopeUpscaler OpenfgGamescopeUpscaler;

/* Upscaling mode selected by the compositor. */
enum {
    OPENFG_GAMESCOPE_MODE_HYBRID = 0,
    OPENFG_GAMESCOPE_MODE_BASELINE = 1,
    OPENFG_GAMESCOPE_MODE_NEURAL = 2,
    OPENFG_GAMESCOPE_MODE_PLUGIN = 3
};

typedef struct OpenfgGamescopeGpu {
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkDevice device;
    /* Queue for OpenFG's internal gate/readback work; may be a second queue in
     * the same family as the compositor command buffer. */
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
    /* EASU/RCAS baseline without a model or gate. sharpening=0 disables
     * RCAS (EASU-only); nonzero keeps RCAS with options.sharpness.
     * baseline_only is kept as a legacy alias for mode BASELINE. */
    uint32_t baseline_only;
    uint32_t sharpening;
    /* OPENFG_GAMESCOPE_MODE_*; plugin_id is required for MODE_PLUGIN and is
     * resolved through the normal OpenFG upscaler plugin registry. */
    uint32_t mode;
    const char* plugin_id;
    /* Number of output/frame slots for non-blocking composition (hybrid and
     * baseline; default 1). deferred_gate records the hybrid motion gate into
     * the compositor command buffer and applies its results one frame later,
     * avoiding a synchronous gate readback wait on the compositor thread. */
    uint32_t frame_ring_size;
    uint32_t deferred_gate;
} OpenfgGamescopeOptions;

uint32_t openfg_gamescope_abi_version(void);

OpenfgGamescopeUpscaler* openfg_gamescope_create(
    const OpenfgGamescopeGpu* gpu,
    const OpenfgGamescopeOptions* options,
    char* error_buffer,
    size_t error_buffer_size);

void openfg_gamescope_destroy(OpenfgGamescopeUpscaler* upscaler);

/* Neural model output scale (2, 3 or 4), or 0 for baseline/plugin modes. */
uint32_t openfg_gamescope_scale(OpenfgGamescopeUpscaler* upscaler);

/* Run the mode-specific prepare stage for one input frame. Hybrid runs the
 * gate/selection stage, neural validates and resizes, baseline only validates,
 * and plugins read back/process/upload synchronously on the OpenFG queue. The
 * input view and image stay in VK_IMAGE_LAYOUT_GENERAL. input_image is needed
 * by plugin mode and may be VK_NULL_HANDLE for other modes.
 * wait_semaphore/wait_value are optional timeline dependencies (the
 * compositor's acquire point). In deferred-gate mode, gate_complete says the
 * previous command containing the recorded gate has completed, and
 * record_gate permits recording this frame's gate pass in record(). */
int openfg_gamescope_prepare(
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
    size_t error_buffer_size);

/* Record the EASU/RCAS baseline (plus selective neural composite in hybrid
 * mode) into the compositor's command buffer. The output image is left in
 * VK_IMAGE_LAYOUT_GENERAL for the compositor's composite shader. */
int openfg_gamescope_record(
    OpenfgGamescopeUpscaler* upscaler,
    VkCommandBuffer command_buffer,
    VkImageView input_view,
    uint32_t input_width,
    uint32_t input_height,
    char* error_buffer,
    size_t error_buffer_size);

VkImage openfg_gamescope_output_image(OpenfgGamescopeUpscaler* upscaler);
VkImageView openfg_gamescope_output_view(OpenfgGamescopeUpscaler* upscaler);
VkFormat openfg_gamescope_output_format(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_output_width(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_output_height(OpenfgGamescopeUpscaler* upscaler);
/* Frame-ring queries for non-blocking compositor output reuse. */
uint32_t openfg_gamescope_frame_ring_size(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_next_frame_slot(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_current_frame_slot(OpenfgGamescopeUpscaler* upscaler);
/* Hybrid deferred-gate state after prepare(): bit 0 = previous gate results
 * were consumed, bit 1 = record() will record a gate pass for this frame. */
uint32_t openfg_gamescope_gate_status(OpenfgGamescopeUpscaler* upscaler);
int openfg_gamescope_hybrid_active(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_selected_tiles(OpenfgGamescopeUpscaler* upscaler);
uint32_t openfg_gamescope_moving_tiles(OpenfgGamescopeUpscaler* upscaler);
const char* openfg_gamescope_fallback_reason(OpenfgGamescopeUpscaler* upscaler);

#ifdef __cplusplus
}
#endif
