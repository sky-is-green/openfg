/* SPDX-License-Identifier: MIT */
#pragma once

#include "openfg/openfg_backend.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace openfg_layer {

/// Thin layer-side wrapper around either the built-in OpenFG backend or an
/// installed external generator plugin implementing openfg_generator_plugin.h.
class GeneratorInstance {
public:
    static std::shared_ptr<GeneratorInstance> createBuiltin(
        const std::string& deviceId,
        const std::string& shaderDir,
        bool crossGpu,
        bool leakInstance,
        const std::function<void(const std::string&)>& log
    );

    static std::shared_ptr<GeneratorInstance> createPlugin(
        const std::string& pluginId,
        const std::string& deviceId,
        const std::string& shaderDir,
        bool crossGpu,
        bool leakInstance,
        const std::function<void(const std::string&)>& log
    );

    GeneratorInstance() = default;
    ~GeneratorInstance();

    GeneratorInstance(const GeneratorInstance&) = delete;
    GeneratorInstance& operator=(const GeneratorInstance&) = delete;

    struct Impl;

private:
    friend class GeneratorContext;
    explicit GeneratorInstance(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
};

class GeneratorContext {
public:
    GeneratorContext(
        GeneratorInstance& instance,
        uint32_t width,
        uint32_t height,
        bool performanceMode,
        bool videoSafe,
        uint32_t colorFormat,
        const std::string& generator,
        openfg::HdrTransfer hdrTransfer = {},
        openfg::PullFds pull = {}
    );
    ~GeneratorContext();

    GeneratorContext(const GeneratorContext&) = delete;
    GeneratorContext& operator=(const GeneratorContext&) = delete;

    openfg::FileDescriptors exportFds() const;
    void dispatch(uint32_t total, bool unsignaled = false);
    void acquire(bool unsignaled = false);
    void idle();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace openfg_layer
