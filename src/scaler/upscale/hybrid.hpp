/* SPDX-License-Identifier: MIT */
#pragma once

#include "scaler/gate/gate_selector.hpp"
#include "scaler/scaler.hpp"
#include "scaler/vulkan.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace openfg::scaler {

struct HybridOptions {
    bool sharpening{true};
    float sharpness{4.0F};
    std::string modelPath;
    std::string gatePath;
    std::string frameGatePath;
    std::optional<float> frameGateThreshold;
    std::optional<float> gateMinScoreOverride;
    GateSelectorConfig selector;
    float heavyPanSpeed{4.5F};
    uint32_t heavyPanFrames{3};
    uint32_t settleFrames{3};
    float activityMs{120.0F};
    uint32_t tileSize{16};
    float maxNeuralArea{0.06F};
    float flickerWeight{0.0F};
    float detailGain{1.0F};
    float neuralSharpen{0.0F};
    bool asyncPrepare{false};
    bool deferredGate{false};
    uint32_t frameRingSize{1};
    bool debugTiles{false};
    std::string debugCsvPath;
    std::string debugMotionCsvPath;
    std::string debugFineCsvPath;
};

/// EASU/RCAS baseline plus selective neural refinement on the tiles chosen by
/// the portable logistic gate. Falls back to EASU when the gate is not
/// confident, the frame format/scale is unsupported, or neural recording
/// fails.
class HybridUpscaler final : public Upscaler {
public:
    HybridUpscaler(
        Runtime& runtime,
        vk::Extent2D input,
        vk::Extent2D output,
        HybridOptions options
    );
    ~HybridUpscaler() override;

    void resize(vk::Extent2D input, vk::Extent2D output) override;
    bool prepare(
        Runtime& runtime,
        const Frame& frame,
        std::string& error
    ) override;
    void record(
        vk::CommandBuffer command,
        vk::ImageView input,
        vk::Extent2D inputExtent
    ) override;
    vk::ImageView view() const override;
    vk::Image image() const override;
    vk::Extent2D outputExtent() const override;
    uint32_t scale() const;

    /// Diagnostics for tests and logs.
    bool hybridActive() const;
    uint32_t selectedTiles() const;
    uint32_t movingTiles() const;
    bool asyncPrepare() const;
    bool lastSceneCut() const;
    uint32_t tileCount() const;
    const char* fallbackReason() const;

    /// Frame-ring / deferred-gate state for the compositor backend.
    uint32_t frameRingSize() const;
    uint32_t nextFrameSlot() const;
    uint32_t currentFrameSlot() const;
    bool deferredGate() const;
    bool gateConsumed() const;
    bool gateWillRecord() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace openfg::scaler
