/* SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>
#include <string>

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

    /// Probability that the tile is a neural win, from 31 canonical features.
    float score(const float* features) const;
};

/// Load the portable gate JSON. Returns an invalid model and sets `error` on
/// any parse, schema, or feature-name problem.
GateModel loadGateModel(const std::string& path, std::string& error);

} // namespace openfg::scaler
