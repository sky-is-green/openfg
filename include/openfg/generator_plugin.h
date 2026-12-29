/* SPDX-License-Identifier: MIT */
#ifndef OPENFG_GENERATOR_PLUGIN_H
#define OPENFG_GENERATOR_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * OpenFG external frame-generator plugin ABI, version 1.
 *
 * A plugin is a shared library with an openfg-plugin.json manifest installed
 * under ~/.local/share/openfg/plugins/generators/<id>/. The Vulkan layer
 * loads it in-process when the configuration says
 * `openfg.generator = "plugin:<id>"`.
 *
 * The ABI mirrors OpenFG's built-in backend: the plugin owns a Vulkan device
 * for the selected GPU and exports
 *   - a two-layer source image (RGBA8 for SDR, RGBA16F for HDR/10-bit),
 *     layer = iteration % 2;
 *   - a three-layer destination image (same colour format), generated frame
 *     i written to layer i (up to 4x; the layer may use fewer);
 *   - an external timeline semaphore.
 * OpenFG imports these file descriptors into the application's Vulkan
 * device, copies the real frame into the source image, calls dispatch(total)
 * for each frame pair and acquire() once per generated frame, waits on the
 * timeline semaphore, and presents the selected destination layer.
 *
 * File descriptors returned by export_fds are owned by the caller and closed
 * after import. Every exported VkImage/VkSemaphore must support the same
 * OPAQUE_FD (same GPU) or DMA_BUF (cross-GPU) handle type and timeline
 * semaphore semantics as OpenFG's built-in backend.
 *
 * Plugins are arbitrary native code with the application's privileges. They
 * are not sandboxed; install only trusted plugins. A missing or invalid plugin
 * is reported in the layer log and the application falls back to presenting
 * its own frames unchanged.
 */

#define OPENFG_GENERATOR_PLUGIN_ABI_VERSION 1u

typedef struct OpenFgGeneratorPluginInfo {
    uint32_t abi_version;   /* must be OPENFG_GENERATOR_PLUGIN_ABI_VERSION */
    const char* id;         /* optional; should match the manifest id */
    const char* name;       /* human-readable name, library lifetime */
    const char* version;    /* plugin version, may be empty */
    const char* license;    /* license identifier, may be empty */
    const char* description;/* may be empty */
    uint32_t min_multiplier;/* >= 2 */
    uint32_t max_multiplier;/* 2..12; capped by OpenFG at 4 */
    uint32_t hdr;           /* 1 if the plugin accepts RGBA16F frames */
} OpenFgGeneratorPluginInfo;

typedef void (*OpenFgGeneratorPluginLogFn)(
    void* user_data,
    const char* message
);

/* All string pointers and the info struct are valid only for the duration
 * of create_instance()/create_context(); copy what the plugin needs. */
typedef struct OpenFgGeneratorPluginCreateInfo {
    const char* device_id;  /* OpenFG GPU selector (auto, PCI, name, vendor:device) */
    const char* shader_dir; /* optional; empty for embedded shaders */
    uint32_t cross_gpu;
    uint32_t leak_instance; /* mimic built-in backend: keep device alive for process exit */
    OpenFgGeneratorPluginLogFn log;
    void* log_user_data;
} OpenFgGeneratorPluginCreateInfo;

typedef struct OpenFgGeneratorPluginContextInfo {
    uint32_t width;
    uint32_t height;
    uint32_t performance_mode;
    uint32_t video_safe;
    uint32_t color_format;  /* VkFormat value: RGBA8_UNORM or RGBA16_SFLOAT */
} OpenFgGeneratorPluginContextInfo;

typedef struct OpenFgGeneratorPluginFds {
    int source_fd;
    int destination_fd;
    int sync_fd;
} OpenFgGeneratorPluginFds;

typedef struct OpenFgGeneratorPluginInstance OpenFgGeneratorPluginInstance;
typedef struct OpenFgGeneratorPluginContext OpenFgGeneratorPluginContext;

/* Required exports. All char* error buffers are caller-owned and should be
 * NUL-terminated on failure when error_size > 0. Functions returning int
 * return 0 on success. */

const OpenFgGeneratorPluginInfo* openfg_generator_plugin_info(void);

OpenFgGeneratorPluginInstance* openfg_generator_plugin_create_instance(
    const OpenFgGeneratorPluginCreateInfo* info,
    char* error,
    size_t error_size
);

void openfg_generator_plugin_destroy_instance(
    OpenFgGeneratorPluginInstance* instance
);

OpenFgGeneratorPluginContext* openfg_generator_plugin_create_context(
    OpenFgGeneratorPluginInstance* instance,
    const OpenFgGeneratorPluginContextInfo* info,
    char* error,
    size_t error_size
);

void openfg_generator_plugin_destroy_context(
    OpenFgGeneratorPluginContext* context
);

int openfg_generator_plugin_export_fds(
    OpenFgGeneratorPluginContext* context,
    OpenFgGeneratorPluginFds* out_fds,
    char* error,
    size_t error_size
);

int openfg_generator_plugin_dispatch(
    OpenFgGeneratorPluginContext* context,
    uint32_t total,
    int unsignaled,
    char* error,
    size_t error_size
);

int openfg_generator_plugin_acquire(
    OpenFgGeneratorPluginContext* context,
    int unsignaled,
    char* error,
    size_t error_size
);

#ifdef __cplusplus
}
#endif

#endif /* OPENFG_GENERATOR_PLUGIN_H */
