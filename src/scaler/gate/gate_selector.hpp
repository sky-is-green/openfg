/* SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <deque>
#include <vector>

namespace openfg::scaler {

struct GateSelectorConfig {
    /// Fraction of tiles selected per frame (0..1). Clamped on use.
    float budget{0.40F};
    /// Number of frames in the causal moving average (1 = raw scores).
    uint32_t smoothingWindow{3};
    /// Probability bonus for tiles selected on the previous frame.
    float hysteresis{0.02F};
    /// Mean absolute score change that resets the history as a scene cut.
    float sceneCutThreshold{0.35F};
    /// Tiles below this smoothed probability are skipped (EASU fallback).
    float minScore{0.80F};
    /// Minimum fraction of changed pixels per tile required for selection
    /// (0 disables motion gating). The budget acts as a maximum, not a target.
    float motionMin{0.0F};
};

/// Causal top-k tile selector with moving-average smoothing, selection
/// hysteresis and a scene-cut reset. Pure CPU logic so it is testable without
/// a GPU.
class GateSelector {
public:
    explicit GateSelector(GateSelectorConfig config = {});

    void reset();

    /// Feed one frame of per-tile probabilities and return the selected tile
    /// indices, best first. `sceneCut` forces a history reset; otherwise the
    /// selector detects a large mean score change itself. If `motion` is
    /// supplied, its entries are per-tile changed-pixel fractions; tiles
    /// below config().motionMin are excluded. The budget is a maximum.
    std::vector<uint32_t> select(
        const std::vector<float>& scores,
        bool sceneCut = false,
        const std::vector<float>* motion = nullptr
    );

    const GateSelectorConfig& config() const { return config_; }
    bool lastSceneCut() const { return lastSceneCut_; }
    const std::vector<uint32_t>& selected() const { return lastSelected_; }
    uint32_t selectedCount() const
    {
        return static_cast<uint32_t>(lastSelected_.size());
    }

private:
    GateSelectorConfig config_;
    std::deque<std::vector<float>> history_;
    std::vector<uint8_t> previous_;
    std::vector<uint32_t> lastSelected_;
    bool lastSceneCut_{false};
};

} // namespace openfg::scaler
