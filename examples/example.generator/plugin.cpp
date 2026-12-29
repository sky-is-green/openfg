/* SPDX-License-Identifier: MIT */
/* Reference OpenFG generator plugin wrapping the built-in flow backend. */

#include "openfg/generator_plugin.h"
#include "openfg/openfg_backend.hpp"

#include <algorithm>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>

struct OpenFgGeneratorPluginInstance {
    std::unique_ptr<openfg::Instance> instance;
};

struct OpenFgGeneratorPluginContext {
    std::unique_ptr<openfg::Context> context;
};

namespace {

    void copyError(const std::string& source, char* error, size_t size) {
        if (!error || size == 0)
            return;
        const size_t count = std::min(source.size(), size - 1);
        std::memcpy(error, source.data(), count);
        error[count] = '\0';
    }

    const OpenFgGeneratorPluginInfo kInfo{
        .abi_version = OPENFG_GENERATOR_PLUGIN_ABI_VERSION,
        .id = "example.generator",
        .name = "Example OpenFG flow generator",
        .version = "1.0.0",
        .license = "MIT",
        .description = "Reference plugin wrapping OpenFG's built-in flow backend.",
        .min_multiplier = 2,
        .max_multiplier = 4,
        .hdr = 1
    };

} // namespace

extern "C" const OpenFgGeneratorPluginInfo* openfg_generator_plugin_info() {
    return &kInfo;
}

extern "C" OpenFgGeneratorPluginInstance*
openfg_generator_plugin_create_instance(
    const OpenFgGeneratorPluginCreateInfo* info,
    char* error,
    size_t error_size
) {
    if (!info || !info->device_id) {
        copyError("missing create info", error, error_size);
        return nullptr;
    }
    try {
        const auto logFn = info->log;
        void* logUser = info->log_user_data;
        const auto log = [logFn, logUser](const std::string& message) {
            if (logFn)
                logFn(logUser, message.c_str());
        };
        auto instance = std::make_unique<OpenFgGeneratorPluginInstance>();
        instance->instance = std::make_unique<openfg::Instance>(
            info->device_id,
            std::filesystem::path(info->shader_dir ? info->shader_dir : ""),
            info->cross_gpu != 0,
            info->leak_instance != 0,
            log
        );
        return instance.release();
    } catch (const std::exception& exception) {
        copyError(exception.what(), error, error_size);
        return nullptr;
    }
}

extern "C" void openfg_generator_plugin_destroy_instance(
    OpenFgGeneratorPluginInstance* instance
) {
    delete instance;
}

extern "C" OpenFgGeneratorPluginContext*
openfg_generator_plugin_create_context(
    OpenFgGeneratorPluginInstance* instance,
    const OpenFgGeneratorPluginContextInfo* info,
    char* error,
    size_t error_size
) {
    if (!instance || !info) {
        copyError("missing context info", error, error_size);
        return nullptr;
    }
    try {
        auto context = std::make_unique<OpenFgGeneratorPluginContext>();
        context->context = std::make_unique<openfg::Context>(
            *instance->instance,
            info->width,
            info->height,
            info->performance_mode != 0,
            info->video_safe != 0,
            static_cast<vk::Format>(info->color_format),
            openfg::Generator::Flow
        );
        return context.release();
    } catch (const std::exception& exception) {
        copyError(exception.what(), error, error_size);
        return nullptr;
    }
}

extern "C" void openfg_generator_plugin_destroy_context(
    OpenFgGeneratorPluginContext* context
) {
    delete context;
}

extern "C" int openfg_generator_plugin_export_fds(
    OpenFgGeneratorPluginContext* context,
    OpenFgGeneratorPluginFds* out_fds,
    char* error,
    size_t error_size
) {
    if (!context || !out_fds) {
        copyError("missing context", error, error_size);
        return 1;
    }
    try {
        const auto fds = context->context->exportFds();
        out_fds->source_fd = fds.sourceFd;
        out_fds->destination_fd = fds.destinationFd;
        out_fds->sync_fd = fds.syncFd;
        return 0;
    } catch (const std::exception& exception) {
        copyError(exception.what(), error, error_size);
        return 1;
    }
}

extern "C" int openfg_generator_plugin_dispatch(
    OpenFgGeneratorPluginContext* context,
    uint32_t total,
    int unsignaled,
    char* error,
    size_t error_size
) {
    if (!context) {
        copyError("missing context", error, error_size);
        return 1;
    }
    try {
        context->context->dispatch(total, unsignaled != 0);
        return 0;
    } catch (const std::exception& exception) {
        copyError(exception.what(), error, error_size);
        return 1;
    }
}

extern "C" int openfg_generator_plugin_acquire(
    OpenFgGeneratorPluginContext* context,
    int unsignaled,
    char* error,
    size_t error_size
) {
    if (!context) {
        copyError("missing context", error, error_size);
        return 1;
    }
    try {
        context->context->acquire(unsignaled != 0);
        return 0;
    } catch (const std::exception& exception) {
        copyError(exception.what(), error, error_size);
        return 1;
    }
}
