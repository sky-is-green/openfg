/* SPDX-License-Identifier: MIT */
/* Minimal OpenFG external upscaler plugin: nearest-neighbour resize. */

#include "openfg/upscaler_plugin.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct ExampleUpscaler {
    uint64_t frames;
} ExampleUpscaler;

static const OpenFgUpscalerPluginInfo kInfo = {
    .abi_version = OPENFG_UPSCALER_PLUGIN_ABI_VERSION,
    .id = "example.upscaler",
    .name = "Example nearest-neighbour upscaler",
    .version = "1.0.0",
    .license = "MIT",
    .description = "Portable test plugin for the OpenFG upscaler ABI.",
    .scale = 0,
    .hdr = 0
};

const OpenFgUpscalerPluginInfo* openfg_upscaler_plugin_info(void) {
    return &kInfo;
}

void* openfg_upscaler_plugin_create(
    const char* options_json,
    char* error,
    size_t error_size
) {
    (void)options_json;
    (void)error;
    (void)error_size;
    return calloc(1, sizeof(ExampleUpscaler));
}

int openfg_upscaler_plugin_process(
    void* handle,
    const uint8_t* input_rgba,
    uint32_t input_width,
    uint32_t input_height,
    uint8_t* output_rgba,
    uint32_t output_width,
    uint32_t output_height,
    uint64_t frame_index,
    char* error,
    size_t error_size
) {
    (void)frame_index;
    ExampleUpscaler* state = (ExampleUpscaler*)handle;
    if (!state || !input_rgba || !output_rgba ||
        input_width == 0 || input_height == 0 ||
        output_width == 0 || output_height == 0) {
        if (error && error_size) {
            strncpy(error, "invalid arguments", error_size - 1);
            error[error_size - 1] = '\0';
        }
        return 1;
    }
    for (uint32_t y = 0; y < output_height; y++) {
        const uint32_t sy = (uint32_t)((uint64_t)y * input_height /
            output_height);
        for (uint32_t x = 0; x < output_width; x++) {
            const uint32_t sx = (uint32_t)((uint64_t)x * input_width /
                output_width);
            const size_t source = ((size_t)sy * input_width + sx) * 4;
            const size_t target = ((size_t)y * output_width + x) * 4;
            memcpy(output_rgba + target, input_rgba + source, 4);
        }
    }
    state->frames++;
    return 0;
}

void openfg_upscaler_plugin_destroy(void* handle) {
    free(handle);
}
