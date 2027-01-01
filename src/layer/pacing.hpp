/* SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

namespace openfg_layer {

enum class GateMode {
    None,
    Manual,
    PresentedCap,
    Fill,
};

/// Effective pacing settings for one frame.
struct PacingPlan {
    /// Presented-rate target after resolving `fill_fps = -1` (display refresh)
    /// and clamping to `max_presented_fps`. 0 means no fractional fill.
    double fillTargetFps{0.0};
    /// Source-rate activation threshold. 0 means no gate (always generate).
    double gateSourceFps{0.0};
    double startThresholdFps{0.0};
    double stopThresholdFps{0.0};
    GateMode gateMode{GateMode::None};
};

/// Resolve fill/gate targets from config/live settings.
///
/// `fillFps`: 0 = off, -1 = detected display refresh, >0 = explicit presented
/// target. `maxPresentedFps`: 0 = off, -1 = detected display refresh, >0 =
/// explicit presented cap. When a fill target is active it becomes the source
/// gate threshold (generation is needed while source < target); when it is
/// absent the existing integer-multiplier gate (`cap / multiplier`) is kept.
PacingPlan resolvePacing(double displayRefresh, double fillFps,
    int maxPresentedFps, unsigned multiplier, unsigned targetFps, bool capped);

/// Fractional frame-insertion accumulator.
///
/// `update()` converts elapsed real time into generated frames for a target
/// presented rate, carrying the fractional remainder across frames and
/// bounding the credit so a short stall cannot cause a large burst.
/// `returnCredit()` restores credit for requested frames that could not be
/// presented (for example a failed swapchain image acquire or a skipped
/// interpolation pair).
class FractionalPacer {
public:
    void reset() { m_owed = 0.0; }
    [[nodiscard]] double owed() const { return m_owed; }

    uint32_t update(double elapsedSeconds, double targetFps,
        uint32_t maxGenerated);
    void returnCredit(uint32_t missed);

private:
    double m_owed{0.0};
};

/// True when generation should stay off because the measured source rate is
/// below the configured floor. `minSourceFps == 0` disables the floor.
bool sourceBelowFloor(double sourceFps, unsigned minSourceFps);

/// Adaptive generated-frame governor for opt-in latency relief.
///
/// It watches whether the previous generated frame's fence was still busy at
/// the next present. A short run of late frames lowers the maximum number of
/// inserted frames (down to zero); a run of calm frames restores one step at
/// a time. The state machine is deliberately small and deterministic so it is
/// covered by unit tests before the live heuristic is tuned.
class LatencyGovernor {
public:
    void reset();
    [[nodiscard]] uint32_t level() const { return m_level; }
    [[nodiscard]] uint32_t limit(uint32_t maxFrames) const;

    /// Record one frame verdict. Returns true when the throttle level changed.
    bool observe(bool late, uint32_t maxFrames);

private:
    uint32_t m_level{0};
    uint32_t m_lateScore{0};
    uint32_t m_calmFrames{0};
};

} // namespace openfg_layer
