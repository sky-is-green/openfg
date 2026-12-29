/* SPDX-License-Identifier: MIT */
#pragma once

#include "scaler/scaler.hpp"
#include "scaler/vulkan.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace openfg::scaler {

struct PluginUpscalerOptions {
    std::string model;
    std::string gate;
    float sharpness{4.0F};
    std::string preset{"balanced"};
    uint32_t tileSize{16};
    float maxNeuralArea{0.06F};
    float detailGain{1.0F};
    float neuralSharpen{0.0F};
};

/// Create an external upscaler from an installed OpenFG upscaler plugin
/// (`--filter plugin:<id>`). Returns nullptr and fills error on load failure.
std::unique_ptr<Upscaler> createPluginUpscaler(
    Runtime& runtime,
    const std::string& pluginId,
    const PluginUpscalerOptions& options,
    std::string& error
);

} // namespace openfg::scaler
