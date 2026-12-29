/* SPDX-License-Identifier: MIT */
#ifndef OPENFG_UPSCALER_PLUGIN_H
#define OPENFG_UPSCALER_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * OpenFG external upscaler plugin ABI, version 1.
 *
 * A plugin is a shared library with an openfg-plugin.json manifest installed
 * under ~/.local/share/openfg/plugins/upscalers/<id>/. OpenFG Control and the
 * CLI can validate/import plugin folders, and openfg-scaler selects one with
 * `--filter plugin:<id>` or `[scaler] filter = "plugin:<id>"`.
 *
 * The v1 bridge is deliberately small and portable: OpenFG reads the captured
 * frame back to host memory, calls process() with tightly packed RGBA8 pixels,
 * and uploads the returned RGBA8 image to Vulkan for presentation. This is a
 * framework/experimentation path, not the zero-copy fast path used by the
 * built-in Vulkan hybrid backend. SDR/sRGB RGBA8 only; HDR/10-bit stays on
 * EASU/RCAS.
 *
 * The input and output buffers are owned by OpenFG and are valid only for the
 * duration of process(). frame_index increases monotonically for the life of
 * the plugin instance. Return 0 on success; any other value is an error and
 * should be described in the error buffer (NUL-terminated by the plugin).
 *
 * options_json is a UTF-8 JSON object containing the current scaler values,
 * for example {"model": "...", "gate": "...", "sharpness": 4, ...}. Unknown
 * keys must be ignored. The plugin may treat `model` and `gate` as paths or
 * arbitrary framework-specific strings.
 */

#define OPENFG_UPSCALER_PLUGIN_ABI_VERSION 1u

typedef struct OpenFgUpscalerPluginInfo {
    uint32_t abi_version;   /* must be OPENFG_UPSCALER_PLUGIN_ABI_VERSION */
    const char* id;         /* optional; should match the manifest id */
    const char* name;       /* human-readable name, library lifetime */
    const char* version;    /* plugin version, may be empty */
    const char* license;    /* license identifier, may be empty */
    const char* description;/* may be empty */
    uint32_t scale;         /* 0 = arbitrary output size, else 2..4 */
    uint32_t hdr;           /* 0 = SDR RGBA8 only (required in v1) */
} OpenFgUpscalerPluginInfo;

/* Metadata for the loaded library. Required export. */
const OpenFgUpscalerPluginInfo* openfg_upscaler_plugin_info(void);

/* Create a plugin instance. Returns NULL on failure and fills error. */
void* openfg_upscaler_plugin_create(
    const char* options_json,
    char* error,
    size_t error_size
);

/* Process one frame. Both buffers are RGBA8, row-major, top-left origin. */
int openfg_upscaler_plugin_process(
    void* instance,
    const uint8_t* input_rgba,
    uint32_t input_width,
    uint32_t input_height,
    uint8_t* output_rgba,
    uint32_t output_width,
    uint32_t output_height,
    uint64_t frame_index,
    char* error,
    size_t error_size
);

/* Destroy an instance and release framework resources. */
void openfg_upscaler_plugin_destroy(void* instance);

#ifdef __cplusplus
}
#endif

#endif /* OPENFG_UPSCALER_PLUGIN_H */
