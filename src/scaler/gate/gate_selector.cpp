/* SPDX-License-Identifier: MIT */

#include "gate_selector.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace openfg::scaler {
namespace {

float meanAbsDifference(
    const std::vector<float>& a,
    const std::vector<float>& b
) {
    if (a.size() != b.size() || a.empty())
        return 0.0F;
    double total = 0.0;
    for (size_t i = 0; i < a.size(); ++i)
        total += std::fabs(static_cast<double>(a[i]) - b[i]);
    return static_cast<float>(total / static_cast<double>(a.size()));
}

} // namespace

GateSelector::GateSelector(GateSelectorConfig config)
    : config_{config}
{
    if (config_.smoothingWindow < 1)
        config_.smoothingWindow = 1;
    config_.budget = std::clamp(config_.budget, 0.0F, 1.0F);
    config_.hysteresis = std::max(0.0F, config_.hysteresis);
    config_.sceneCutThreshold = std::max(0.0F, config_.sceneCutThreshold);
}

void GateSelector::reset()
{
    history_.clear();
    previous_.clear();
    lastSelected_.clear();
    lastSceneCut_ = false;
}

std::vector<uint32_t> GateSelector::select(
    const std::vector<float>& scores,
    bool sceneCut,
    const std::vector<float>* motion
) {
    lastSceneCut_ = false;
    lastSelected_.clear();
    if (scores.empty()) {
        reset();
        return {};
    }
    const size_t count = scores.size();
    if (!previous_.empty() && previous_.size() != count) {
        history_.clear();
        previous_.clear();
    }
    if (!sceneCut && !history_.empty())
        sceneCut = meanAbsDifference(scores, history_.back()) >
            config_.sceneCutThreshold;
    if (sceneCut) {
        lastSceneCut_ = true;
        history_.clear();
        previous_.assign(count, 0);
    }
    if (previous_.empty())
        previous_.assign(count, 0);

    history_.push_back(scores);
    while (history_.size() > config_.smoothingWindow)
        history_.pop_front();

    std::vector<float> smoothed(count, 0.0F);
    for (const auto& frame : history_) {
        for (size_t i = 0; i < count; ++i)
            smoothed[i] += frame[i];
    }
    const float scale = 1.0F / static_cast<float>(history_.size());
    for (auto& value : smoothed)
        value *= scale;

    const size_t wanted = static_cast<size_t>(std::llround(
        static_cast<double>(config_.budget) * static_cast<double>(count)));
    if (wanted == 0) {
        previous_.assign(count, 0);
        return {};
    }

    const bool gateMotion = config_.motionMin > 0.0F;
    const bool haveMotion = motion && motion->size() == count;
    std::vector<uint32_t> candidates;
    candidates.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        if (!std::isfinite(smoothed[i]) ||
            smoothed[i] < config_.minScore)
            continue;
        if (gateMotion && (!haveMotion || (*motion)[i] < config_.motionMin))
            continue;
        candidates.push_back(i);
    }
    std::stable_sort(candidates.begin(), candidates.end(),
        [&](uint32_t a, uint32_t b) {
            const float rankA = smoothed[a] +
                (previous_[a] != 0 ? config_.hysteresis : 0.0F);
            const float rankB = smoothed[b] +
                (previous_[b] != 0 ? config_.hysteresis : 0.0F);
            if (rankA != rankB)
                return rankA > rankB;
            return a < b;
        });
    if (candidates.size() > wanted)
        candidates.resize(wanted);
    lastSelected_ = std::move(candidates);

    previous_.assign(count, 0);
    for (const uint32_t index : lastSelected_)
        previous_[index] = 1;
    return lastSelected_;
}

} // namespace openfg::scaler
