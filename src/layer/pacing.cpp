/* SPDX-License-Identifier: MIT */

#include "pacing.hpp"

#include <algorithm>
#include <cmath>

namespace openfg_layer {

PacingPlan resolvePacing(double displayRefresh, double fillFps,
    int maxPresentedFps, unsigned multiplier, unsigned targetFps,
    bool capped) {
    PacingPlan plan;
    const double refresh = displayRefresh > 0.0 ? displayRefresh : 0.0;
    const double maximumMultiplier = static_cast<double>(
        std::clamp(multiplier, 2u, 4u));

    double cap = 0.0;
    if (maxPresentedFps < 0)
        cap = refresh;
    else if (maxPresentedFps > 0)
        cap = static_cast<double>(maxPresentedFps);

    double fill = 0.0;
    if (fillFps < 0.0)
        fill = refresh > 0.0 ? refresh : cap;
    else if (fillFps > 0.0)
        fill = fillFps;
    if (fill > 0.0 && cap > 0.0)
        fill = std::min(fill, cap);
    plan.fillTargetFps = fill;

    const double manual = targetFps > 0
        ? static_cast<double>(targetFps)
        : 0.0;

    if (fill > 0.0) {
        if (manual > 0.0 && manual < fill) {
            plan.gateMode = GateMode::Manual;
            plan.gateSourceFps = manual;
            plan.startThresholdFps = capped ? manual * 1.03 : manual * 0.95;
            plan.stopThresholdFps = manual * 1.05;
        } else {
            plan.gateMode = GateMode::Fill;
            plan.gateSourceFps = fill;
            plan.startThresholdFps = capped ? fill * 0.995 : fill * 0.99;
            plan.stopThresholdFps = fill * 1.01;
        }
        return plan;
    }

    double autoThreshold = 0.0;
    bool presented = false;
    if (cap > 0.0) {
        autoThreshold = cap / maximumMultiplier;
        presented = true;
    }

    if (manual > 0.0 && (!presented || manual < autoThreshold)) {
        plan.gateMode = GateMode::Manual;
        plan.gateSourceFps = manual;
        plan.startThresholdFps = capped ? manual * 1.03 : manual * 0.95;
        plan.stopThresholdFps = manual * 1.05;
    } else if (presented) {
        plan.gateMode = GateMode::PresentedCap;
        plan.gateSourceFps = autoThreshold;
        plan.startThresholdFps = capped
            ? autoThreshold * 1.03 : autoThreshold * 1.005;
        plan.stopThresholdFps = autoThreshold * 1.05;
    }
    return plan;
}

uint32_t FractionalPacer::update(double elapsedSeconds, double targetFps,
    uint32_t maxGenerated) {
    if (!(targetFps > 0.0) || maxGenerated == 0) {
        m_owed = 0.0;
        return 0;
    }
    if (!(elapsedSeconds > 0.0) || elapsedSeconds > 0.5) {
        m_owed = 0.0;
        return 0;
    }

    m_owed += elapsedSeconds * targetFps - 1.0;
    uint32_t count = 0;
    if (m_owed >= 1.0) {
        const double requested = std::floor(m_owed);
        count = static_cast<uint32_t>(
            std::min(requested, static_cast<double>(maxGenerated)));
    }
    m_owed -= static_cast<double>(count);
    m_owed = std::clamp(m_owed, 0.0, 1.0);
    return count;
}

void FractionalPacer::returnCredit(uint32_t missed) {
    if (missed == 0)
        return;
    m_owed = std::clamp(m_owed + static_cast<double>(missed), 0.0, 1.0);
}

bool sourceBelowFloor(double sourceFps, unsigned minSourceFps) {
    return minSourceFps > 0 && sourceFps > 0.0 &&
        sourceFps < static_cast<double>(minSourceFps);
}

namespace {
    constexpr uint32_t kLateEventsPerThrottleStep = 3;
    constexpr uint32_t kCalmFramesPerRecoveryStep = 60;
}

void LatencyGovernor::reset() {
    m_level = 0;
    m_lateScore = 0;
    m_calmFrames = 0;
}

uint32_t LatencyGovernor::limit(uint32_t maxFrames) const {
    return maxFrames > m_level ? maxFrames - m_level : 0;
}

bool LatencyGovernor::observe(bool late, uint32_t maxFrames) {
    const uint32_t previousLevel = m_level;
    if (m_level > maxFrames) {
        m_level = maxFrames;
        m_calmFrames = 0;
    }
    if (maxFrames == 0) {
        reset();
        return previousLevel != 0;
    }

    if (late) {
        m_calmFrames = 0;
        if (m_level < maxFrames) {
            if (++m_lateScore >= kLateEventsPerThrottleStep) {
                m_lateScore = 0;
                m_level++;
            }
        } else {
            m_lateScore = 0;
        }
    } else if (m_level > 0) {
        if (m_lateScore > 0)
            m_lateScore--;
        if (++m_calmFrames >= kCalmFramesPerRecoveryStep) {
            m_calmFrames = 0;
            m_level--;
        }
    } else if (m_lateScore > 0) {
        m_lateScore--;
    }
    return m_level != previousLevel;
}

} // namespace openfg_layer
