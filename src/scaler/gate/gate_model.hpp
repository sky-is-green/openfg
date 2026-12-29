/* SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace openfg::scaler {

/// Portable logistic tile gate loaded from the public gate JSON.
///
/// The JSON stores feature names, scaler mean/scale and logistic
/// coefficients. Feature names are mapped onto the canonical feature order of
/// GateFeaturePass, so a reordered or reduced feature list still works.
struct GateModel {
    std::string name;
    std::array<uint32_t, 31> featureIndex{};
    std::array<float, 31> mean{};
    std::array<float, 31> scale{};
    std::array<float, 31> coef{};
    float intercept{};
    bool valid{};
    // Optional feature-space OOD gate (Mahalanobis distance over selected
    // canonical features). A frame whose median tile distance exceeds
    // `oodFrameThreshold` falls back to EASU.
    std::vector<uint32_t> oodFeatureIndex;
    std::vector<float> oodMean;
    std::vector<float> oodScale;
    std::vector<float> oodPrecision;
    float oodFrameThreshold{};
    bool hasOod{};
    /// Optional recommended minimum tile score carried by the gate JSON.
    float minScore{};
    bool hasMinScore{};
    /// Output scale plate the gate was trained for (2..4; default 2 for
    /// legacy gate JSON files that do not carry a scale field).
    uint32_t outputScale{2};
    bool hasOutputScale{};

    /// Probability that the tile is a neural win, from 31 canonical features.
    float score(const float* features) const;

    /// Mahalanobis OOD distance for one tile; 0 when no OOD model is loaded.
    float oodDistance(const float* features) const;
};

/// Load the portable gate JSON. Returns an invalid model and sets `error` on
/// any parse, schema, or feature-name problem.
GateModel loadGateModel(const std::string& path, std::string& error);

/// Optional frame-level abstention gate: a small logistic model over summary
/// statistics of the per-tile gate scores. When its probability is below the
/// threshold, the runtime keeps EASU/RCAS for the whole frame.
struct FrameGateModel {
    std::string name;
    std::vector<std::string> featureNames;
    std::vector<float> mean;
    std::vector<float> scale;
    std::vector<float> coef;
    float intercept{};
    float threshold{0.5F};
    bool valid{};

    float score(const std::vector<float>& values) const;
};


/// Load an optional frame-abstention gate JSON.
FrameGateModel loadFrameGateModel(
    const std::string& path,
    std::string& error
);

} // namespace openfg::scaler
