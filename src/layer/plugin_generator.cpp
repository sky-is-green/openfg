/* SPDX-License-Identifier: MIT */

#include "plugin_generator.hpp"

#include "openfg/generator_plugin.h"
#include "plugin/plugin_registry.hpp"

#include <cstring>
#include <unistd.h>
#include <dlfcn.h>
#include <stdexcept>
#include <string>
#include <utility>

namespace openfg_layer {
namespace {

    using InfoFn = const OpenFgGeneratorPluginInfo* (*)(void);
    using CreateInstanceFn = OpenFgGeneratorPluginInstance* (*)(
        const OpenFgGeneratorPluginCreateInfo*, char*, size_t);
    using DestroyInstanceFn = void (*)(OpenFgGeneratorPluginInstance*);
    using CreateContextFn = OpenFgGeneratorPluginContext* (*)(
        OpenFgGeneratorPluginInstance*,
        const OpenFgGeneratorPluginContextInfo*, char*, size_t);
    using DestroyContextFn = void (*)(OpenFgGeneratorPluginContext*);
    using ExportFdsFn = int (*)(
        OpenFgGeneratorPluginContext*, OpenFgGeneratorPluginFds*,
        char*, size_t);
    using DispatchFn = int (*)(
        OpenFgGeneratorPluginContext*, uint32_t, int, char*, size_t);
    using AcquireFn = int (*)(
        OpenFgGeneratorPluginContext*, int, char*, size_t);

    struct PluginLibrary {
        void* handle{};
        InfoFn info{};
        CreateInstanceFn createInstance{};
        DestroyInstanceFn destroyInstance{};
        CreateContextFn createContext{};
        DestroyContextFn destroyContext{};
        ExportFdsFn exportFds{};
        DispatchFn dispatch{};
        AcquireFn acquire{};
        OpenFgGeneratorPluginInfo metadata{};

        ~PluginLibrary() {
            if (handle)
                dlclose(handle);
        }

        bool load(const openfg::plugin::Info& manifest, std::string& error) {
            handle = dlopen(manifest.library.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!handle) {
                const char* message = dlerror();
                error = std::string("cannot load generator plugin '") +
                    manifest.id + "': " + (message ? message : "dlopen failed");
                return false;
            }
            const auto symbol = [&](const char* name, auto& target) {
                dlerror();
                void* value = dlsym(handle, name);
                const char* message = dlerror();
                if (message || !value) {
                    error = std::string("generator plugin '") + manifest.id +
                        "' is missing symbol " + name;
                    return false;
                }
                std::memcpy(&target, &value, sizeof(target));
                return true;
            };
            if (!symbol("openfg_generator_plugin_info", info) ||
                !symbol("openfg_generator_plugin_create_instance",
                    createInstance) ||
                !symbol("openfg_generator_plugin_destroy_instance",
                    destroyInstance) ||
                !symbol("openfg_generator_plugin_create_context",
                    createContext) ||
                !symbol("openfg_generator_plugin_destroy_context",
                    destroyContext) ||
                !symbol("openfg_generator_plugin_export_fds", exportFds) ||
                !symbol("openfg_generator_plugin_dispatch", dispatch) ||
                !symbol("openfg_generator_plugin_acquire", acquire))
                return false;
            const OpenFgGeneratorPluginInfo* pointer = info();
            if (!pointer) {
                error = std::string("generator plugin '") + manifest.id +
                    "' returned no metadata";
                return false;
            }
            metadata = *pointer;
            if (metadata.abi_version !=
                OPENFG_GENERATOR_PLUGIN_ABI_VERSION) {
                error = std::string("generator plugin '") + manifest.id +
                    "' has unsupported ABI version " +
                    std::to_string(metadata.abi_version);
                return false;
            }
            if (metadata.id && *metadata.id &&
                manifest.id != metadata.id) {
                error = std::string("generator plugin '") + manifest.id +
                    "' reports a different id '" + metadata.id + "'";
                return false;
            }
            if (metadata.min_multiplier > metadata.max_multiplier ||
                metadata.max_multiplier < 2) {
                error = std::string("generator plugin '") + manifest.id +
                    "' has invalid multiplier metadata";
                return false;
            }
            return true;
        }
    };

    void logBridge(void* user, const char* message) {
        if (!user || !message)
            return;
        auto* callback = static_cast<
            const std::function<void(const std::string&)>*>(user);
        if (callback && *callback)
            (*callback)(message);
    }

} // namespace

struct GeneratorInstance::Impl {
    bool plugin{false};
    std::shared_ptr<openfg::Instance> builtin;
    std::shared_ptr<PluginLibrary> library;
    OpenFgGeneratorPluginInstance* pluginInstance{};
    std::function<void(const std::string&)> log;
    std::string pluginId;
};

std::shared_ptr<GeneratorInstance> GeneratorInstance::createBuiltin(
    const std::string& deviceId,
    const std::string& shaderDir,
    bool crossGpu,
    bool leakInstance,
    const std::function<void(const std::string&)>& log
) {
    auto impl = std::make_unique<Impl>();
    impl->plugin = false;
    impl->log = log;
    impl->builtin = std::make_shared<openfg::Instance>(
        deviceId,
        shaderDir,
        crossGpu,
        leakInstance,
        log ? log : std::function<void(const std::string&)>{}
    );
    return std::shared_ptr<GeneratorInstance>(
        new GeneratorInstance(std::move(impl)));
}

std::shared_ptr<GeneratorInstance> GeneratorInstance::createPlugin(
    const std::string& pluginId,
    const std::string& deviceId,
    const std::string& shaderDir,
    bool crossGpu,
    bool leakInstance,
    const std::function<void(const std::string&)>& log
) {
    openfg::plugin::Info manifest;
    std::string error;
    if (!openfg::plugin::findPlugin(
            openfg::plugin::Kind::Generator, pluginId, manifest, error))
        throw std::runtime_error(error);
    auto library = std::make_shared<PluginLibrary>();
    if (!library->load(manifest, error))
        throw std::runtime_error(error);
    auto impl = std::make_unique<Impl>();
    impl->plugin = true;
    impl->library = std::move(library);
    impl->log = log;
    impl->pluginId = pluginId;
    const OpenFgGeneratorPluginCreateInfo info{
        .device_id = deviceId.c_str(),
        .shader_dir = shaderDir.c_str(),
        .cross_gpu = crossGpu ? 1u : 0u,
        .leak_instance = leakInstance ? 1u : 0u,
        .log = log ? &logBridge : nullptr,
        .log_user_data = log ? &impl->log : nullptr
    };
    char errorBuffer[1024]{};
    impl->pluginInstance = impl->library->createInstance(
        &info, errorBuffer, sizeof(errorBuffer));
    if (!impl->pluginInstance)
        throw std::runtime_error(errorBuffer[0] ? errorBuffer :
            "generator plugin instance creation failed");
    return std::shared_ptr<GeneratorInstance>(
        new GeneratorInstance(std::move(impl)));
}

GeneratorInstance::GeneratorInstance(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl)) {}

GeneratorInstance::~GeneratorInstance() {
    if (!m_impl)
        return;
    if (m_impl->plugin && m_impl->pluginInstance &&
        m_impl->library && m_impl->library->destroyInstance)
        m_impl->library->destroyInstance(m_impl->pluginInstance);
    m_impl->pluginInstance = nullptr;
    m_impl->library.reset();
    m_impl->builtin.reset();
}

struct GeneratorContext::Impl {
    bool plugin{false};
    std::unique_ptr<openfg::Context> builtin;
    std::shared_ptr<PluginLibrary> library;
    OpenFgGeneratorPluginContext* pluginContext{};
};

GeneratorContext::GeneratorContext(
    GeneratorInstance& instance,
    uint32_t width,
    uint32_t height,
    bool performanceMode,
    bool videoSafe,
    uint32_t colorFormat,
    const std::string& generator,
    openfg::HdrTransfer hdrTransfer,
    openfg::PullFds pull
) {
    if (!instance.m_impl)
        throw std::runtime_error("generator instance is not initialized");
    auto impl = std::make_unique<Impl>();
    if (generator.starts_with("plugin:")) {
        if (pull.sourceFd >= 0 || pull.destinationFd >= 0) {
            if (pull.sourceFd >= 0) ::close(pull.sourceFd);
            if (pull.destinationFd >= 0) ::close(pull.destinationFd);
            throw std::runtime_error(
                "external generator plugins do not support pull transport");
        }
        auto& owner = *instance.m_impl;
        if (!owner.plugin || !owner.pluginInstance || !owner.library)
            throw std::runtime_error(
                "external generator plugin instance is not loaded");
        if (colorFormat != VK_FORMAT_R8G8B8A8_UNORM &&
            owner.library->metadata.hdr == 0)
            throw std::runtime_error(
                "generator plugin '" + owner.pluginId +
                "' does not support HDR/10-bit frames");
        impl->plugin = true;
        impl->library = owner.library;
        const OpenFgGeneratorPluginContextInfo info{
            .width = width,
            .height = height,
            .performance_mode = performanceMode ? 1u : 0u,
            .video_safe = videoSafe ? 1u : 0u,
            .color_format = colorFormat
        };
        char error[1024]{};
        impl->pluginContext = owner.library->createContext(
            owner.pluginInstance, &info, error, sizeof(error));
        if (!impl->pluginContext)
            throw std::runtime_error(error[0] ? error :
                "generator plugin context creation failed");
    } else {
        if (!instance.m_impl->builtin)
            throw std::runtime_error("built-in generator instance missing");
        openfg::Generator builtinGenerator{openfg::Generator::Flow};
        if (generator == "ffx")
            builtinGenerator = openfg::Generator::Ffx;
        else if (generator == "blend")
            builtinGenerator = openfg::Generator::Blend;
        else if (generator == "hold")
            builtinGenerator = openfg::Generator::Hold;
        impl->builtin = std::make_unique<openfg::Context>(
            *instance.m_impl->builtin,
            width,
            height,
            performanceMode,
            videoSafe,
            static_cast<vk::Format>(colorFormat),
            builtinGenerator,
            hdrTransfer,
            pull
        );
    }
    m_impl = std::move(impl);
}

GeneratorContext::~GeneratorContext() {
    if (!m_impl)
        return;
    if (m_impl->plugin && m_impl->pluginContext && m_impl->library &&
        m_impl->library->destroyContext)
        m_impl->library->destroyContext(m_impl->pluginContext);
    m_impl->pluginContext = nullptr;
    m_impl->library.reset();
    m_impl->builtin.reset();
}

openfg::FileDescriptors GeneratorContext::exportFds() const {
    if (!m_impl->plugin)
        return m_impl->builtin->exportFds();
    OpenFgGeneratorPluginFds fds{-1, -1, -1};
    char error[1024]{};
    if (m_impl->library->exportFds(
            m_impl->pluginContext, &fds, error, sizeof(error)) != 0)
        throw std::runtime_error(error[0] ? error :
            "generator plugin export_fds failed");
    return {
        .sourceFd = fds.source_fd,
        .destinationFd = fds.destination_fd,
        .syncFd = fds.sync_fd
    };
}

void GeneratorContext::dispatch(uint32_t total, bool unsignaled) {
    if (!m_impl->plugin) {
        m_impl->builtin->dispatch(total, unsignaled);
        return;
    }
    char error[1024]{};
    if (m_impl->library->dispatch(m_impl->pluginContext, total,
            unsignaled ? 1 : 0, error, sizeof(error)) != 0)
        throw std::runtime_error(error[0] ? error :
            "generator plugin dispatch failed");
}

void GeneratorContext::acquire(bool unsignaled) {
    if (!m_impl->plugin) {
        m_impl->builtin->acquire(unsignaled);
        return;
    }
    char error[1024]{};
    if (m_impl->library->acquire(m_impl->pluginContext,
            unsignaled ? 1 : 0, error, sizeof(error)) != 0)
        throw std::runtime_error(error[0] ? error :
            "generator plugin acquire failed");
}

void GeneratorContext::idle() {
    if (!m_impl->plugin)
        m_impl->builtin->idle();
}

} // namespace openfg_layer
