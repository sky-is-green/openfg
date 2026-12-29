/* SPDX-License-Identifier: MIT */
#pragma once

#include "scaler/vulkan.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace openfg::scaler {

// Feature order produced by GateFeaturePass and consumed by the portable
// logistic gate JSON. Matches tools/scaler-lab/GATE.md.
inline constexpr std::array<const char*, 31> kGateFeatureNames = {
    "low_luma_mean", "low_luma_std", "low_luma_p10", "low_luma_p90",
    "low_grad_mean", "low_grad_std", "low_grad_p90", "low_edge_density",
    "low_lap_var", "low_hf_mean", "low_hf_p90",
    "low_local_std_mean", "low_local_std_std",
    "low_color_std_mean", "low_sat_mean", "low_sat_std",
    "low_dark_frac", "low_bright_frac", "low_grad_anisotropy",
    "easu_luma_mean", "easu_luma_std", "easu_grad_mean", "easu_grad_p90",
    "easu_lap_var", "easu_hf_mean", "easu_hf_p90",
    "easu_bicubic_diff_mean", "easu_bicubic_diff_p90",
    "easu_bicubic_diff_std", "easu_bicubic_grad_mean",
    "easu_clip_frac"
};

struct GateTile {
    uint32_t x{};
    uint32_t y{};
    uint32_t width{};
    uint32_t height{};
};

/// Sampled input images for the gate pass. Both views must be valid and in
/// VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL. Low is RGBA8 (or BGRA8 when
/// swapRedBlue is set); EASU is either RGBA8 or RGBA32F (quantized to 8-bit
/// by the pass to match the fixed vector).
struct GateFeatureInputs {
    vk::ImageView low{};
    vk::ImageView easu{};
    bool swapRedBlue{false};
};

/// Reusable Vulkan gate-feature pass.
///
/// Pipelines, descriptor sets and intermediate buffers are created once for a
/// given low-resolution extent and reused across frames. The pass reads the
/// low-resolution input and the EASU output directly on the GPU and leaves 31
/// floats per tile in a host-readable buffer.
class GateFeaturePass {
public:
    GateFeaturePass(
        Runtime& runtime,
        uint32_t lowWidth,
        uint32_t lowHeight,
        uint32_t tile,
        uint32_t fineTile = 16,
        uint32_t scale = 2
    );
    ~GateFeaturePass();

    GateFeaturePass(const GateFeaturePass&) = delete;
    GateFeaturePass& operator=(const GateFeaturePass&) = delete;

    void resize(
        uint32_t lowWidth,
        uint32_t lowHeight,
        uint32_t tile,
        uint32_t fineTile = 16,
        uint32_t scale = 2
    );

    /// Upload tightly packed RGBA8 low and EASU images for standalone/tests.
    /// Runtime users can instead pass live image views to record().
    bool uploadInputs(
        const uint8_t* lowRgba,
        const uint8_t* easuRgba,
        std::string& error
    );

    /// Record the full feature pass into an existing command buffer.
    bool record(
        vk::CommandBuffer command,
        const GateFeatureInputs& inputs,
        std::string& error
    );

    /// Two-stage recording: stage 1 computes low-res detail maps and temporal
    /// motion; stage 2 computes high-res gate features and fine salience.
    bool recordMotionStage(
        vk::CommandBuffer command,
        const GateFeatureInputs& inputs,
        std::string& error,
        bool computeFlicker = true
    );
    bool recordFeatureStage(
        vk::CommandBuffer command,
        std::string& error
    );

    /// Read the features written by the most recent record() after the
    /// command buffer has completed. Sized to tileCount() * 31.
    bool read(std::vector<float>& features, std::string& error);

    /// Read per-motion-tile temporal stats from the most recent record().
    /// Six floats per 64px motion tile: mean absolute luma difference,
    /// changed-pixel fraction, best shift dx/dy in low-res pixels,
    /// motion-compensated mean absolute residual, reserved. The first frame
    /// reports zero motion and primes the previous-luma buffer.
    bool readMotion(std::vector<float>& motion, std::string& error);

    /// Read per-fine-tile salience values computed from the full-resolution
    /// low-res detail buffers.
    bool readFine(std::vector<float>& salience, std::string& error);

    /// Read per-fine-tile temporal HF derivative stats (two floats per fine
    /// tile: max absolute motion-compensated HF change, mean change).
    bool readFlicker(std::vector<float>& flicker, std::string& error);

    /// Read per-fine-tile temporal motion stats (six floats per fine tile:
    /// raw mean absolute luma difference, 3x3-smoothed mean absolute luma
    /// difference, changed fractions above 2/255 and 4/255, and maximum raw
    /// and smoothed absolute luma differences).
    bool readFineMotion(std::vector<float>& motion, std::string& error);

    const std::vector<GateTile>& tiles() const;
    uint32_t tileCount() const;
    uint32_t motionTileSize() const;
    uint32_t motionTileCount() const;
    uint32_t fineTileCount() const;
    uint32_t lowWidth() const;
    uint32_t lowHeight() const;
    uint32_t tile() const;
    uint32_t fineTileSize() const;
    uint32_t scale() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// One-shot convenience wrapper used by the standalone gate extractor.
/// Creates a temporary cached pass, uploads the buffers and returns the
/// per-tile features in tile row-major order.
bool extractGateFeatures(
    Runtime& runtime,
    const uint8_t* lowRgba,
    uint32_t lowWidth,
    uint32_t lowHeight,
    const uint8_t* easuRgba,
    uint32_t highWidth,
    uint32_t highHeight,
    uint32_t tile,
    std::vector<float>& features,
    std::vector<GateTile>& tiles,
    std::string& error,
    double* gpuMilliseconds = nullptr
);

} // namespace openfg::scaler
