/* SPDX-License-Identifier: MIT */

#include "layer/pacing.hpp"

#include <cmath>
#include <cstdio>

namespace {

    int failures{0};

    void expect(bool condition, const char* message) {
        if (condition)
            return;
        std::fprintf(stderr, "FAIL: %s\n", message);
        failures++;
    }

    bool near(double actual, double expected, double tolerance = 0.001) {
        return std::abs(actual - expected) <= tolerance;
    }

}

int main() {
    using namespace openfg_layer;

    const auto legacy = resolvePacing(165.0, 0.0, -1, 2, 0, false);
    expect(legacy.fillTargetFps == 0.0, "no fill target by default");
    expect(legacy.gateMode == GateMode::PresentedCap,
        "legacy presented cap gate");
    expect(near(legacy.gateSourceFps, 82.5), "refresh divided by multiplier");
    expect(near(legacy.startThresholdFps, 82.5 * 1.005),
        "legacy adaptive presented start threshold");
    expect(near(legacy.stopThresholdFps, 82.5 * 1.05),
        "legacy stop threshold");

    const auto capped = resolvePacing(165.0, 0.0, -1, 2, 0, true);
    expect(near(capped.startThresholdFps, 82.5 * 1.03),
        "legacy capped start threshold");

    const auto manual = resolvePacing(165.0, 0.0, -1, 2, 60, false);
    expect(manual.gateMode == GateMode::Manual,
        "manual gate wins below the cap");
    expect(near(manual.gateSourceFps, 60.0), "manual gate value");
    expect(near(manual.startThresholdFps, 57.0),
        "manual adaptive start threshold");
    expect(near(manual.stopThresholdFps, 63.0), "manual stop threshold");

    const auto capWins = resolvePacing(165.0, 0.0, -1, 2, 100, false);
    expect(capWins.gateMode == GateMode::PresentedCap,
        "smaller presented cap wins over manual gate");
    expect(near(capWins.gateSourceFps, 82.5), "cap gate value");

    const auto fill = resolvePacing(165.0, 144.0, 0, 2, 0, false);
    expect(near(fill.fillTargetFps, 144.0), "explicit fill target");
    expect(fill.gateMode == GateMode::Fill, "fill gate mode");
    expect(near(fill.gateSourceFps, 144.0), "fill gate is presented target");
    expect(near(fill.startThresholdFps, 144.0 * 0.99),
        "fill adaptive start threshold");
    expect(near(fill.stopThresholdFps, 144.0 * 1.01),
        "fill stop threshold");

    const auto fillCapped = resolvePacing(165.0, 144.0, 0, 2, 0, true);
    expect(near(fillCapped.startThresholdFps, 144.0 * 0.995),
        "fill capped start threshold");

    const auto fillAuto = resolvePacing(165.0, -1.0, 0, 4, 0, false);
    expect(near(fillAuto.fillTargetFps, 165.0),
        "fill auto resolves to display refresh");
    expect(near(fillAuto.gateSourceFps, 165.0),
        "fill auto gate matches refresh");

    const auto fillClamped = resolvePacing(165.0, -1.0, 120, 4, 0, false);
    expect(near(fillClamped.fillTargetFps, 120.0),
        "fill target is clamped by the presented cap");
    expect(near(fillClamped.gateSourceFps, 120.0),
        "clamped fill target is the gate");

    const auto fillFallback = resolvePacing(0.0, -1.0, 120, 4, 0, false);
    expect(near(fillFallback.fillTargetFps, 120.0),
        "fill auto falls back to an explicit cap when refresh is unknown");

    const auto fillUnresolved = resolvePacing(0.0, -1.0, 0, 4, 0, false);
    expect(fillUnresolved.fillTargetFps == 0.0 &&
        fillUnresolved.gateMode == GateMode::None,
        "unresolved fill auto disables the target");

    const auto fillManual = resolvePacing(165.0, 144.0, 0, 4, 100, false);
    expect(fillManual.gateMode == GateMode::Manual,
        "manual source gate can be stricter than fill");
    expect(near(fillManual.gateSourceFps, 100.0),
        "manual gate value under fill");
    expect(near(fillManual.fillTargetFps, 144.0),
        "fill target remains when manual gate is lower");

    FractionalPacer pacer;
    const double sixty = 1.0 / 60.0;
    const uint32_t first = pacer.update(sixty, 165.0, 3);
    const uint32_t second = pacer.update(sixty, 165.0, 3);
    const uint32_t third = pacer.update(sixty, 165.0, 3);
    const uint32_t fourth = pacer.update(sixty, 165.0, 3);
    expect(first + second + third + fourth == 7,
        "60 -> 165 adds an average 1.75 generated frames per real frame");
    expect(first <= 2 && second <= 2 && third <= 2 && fourth <= 2,
        "2.75x cadence distributes without a three-frame burst");

    pacer.reset();
    const uint32_t half0 = pacer.update(sixty, 90.0, 3);
    const uint32_t half1 = pacer.update(sixty, 90.0, 3);
    expect(half0 + half1 == 1, "60 -> 90 averages one generated per two frames");
    expect(pacer.owed() >= 0.0 && pacer.owed() <= 1.0,
        "fractional credit stays bounded");

    pacer.reset();
    expect(pacer.update(1.0 / 90.0, 60.0, 3) == 0,
        "source above fill target inserts nothing");
    expect(pacer.owed() == 0.0, "source above target does not bank debt");
    expect(pacer.update(1.0 / 30.0, 60.0, 3) == 1,
        "a slow frame inserts immediately after the debt-free idle frame");

    pacer.reset();
    uint32_t cappedTotal = 0;
    for (int i = 0; i < 4; i++)
        cappedTotal += pacer.update(1.0 / 30.0, 165.0, 1);
    expect(cappedTotal == 4, "maxGenerated bounds every frame");
    expect(pacer.owed() <= 1.0, "unreachable target credit is bounded");

    pacer.reset();
    expect(pacer.update(sixty, 90.0, 3) == 0, "first half of fractional cycle");
    expect(near(pacer.owed(), 0.5), "fractional credit after first frame");
    pacer.returnCredit(1);
    expect(near(pacer.owed(), 1.0), "returned credit is restored");
    expect(pacer.update(sixty, 90.0, 3) == 1,
        "restored credit produces the deferred frame");

    pacer.reset();
    expect(pacer.update(0.6, 165.0, 3) == 0 && pacer.owed() == 0.0,
        "a long stall resets instead of bursting");

    expect(!sourceBelowFloor(24.0, 0), "min source floor off");
    expect(sourceBelowFloor(18.0, 24), "source below the floor");
    expect(!sourceBelowFloor(24.0, 24), "source at the floor generates");
    expect(!sourceBelowFloor(0.0, 24), "unmeasured source does not trip floor");

    LatencyGovernor governor;
    expect(governor.limit(1) == 1, "governor starts at full budget");
    expect(!governor.observe(false, 1), "calm frame keeps level zero");
    expect(!governor.observe(true, 1) && !governor.observe(true, 1) &&
        governor.level() == 0, "one or two late frames do not throttle yet");
    expect(governor.observe(true, 1) && governor.level() == 1,
        "three late frames throttle one step");
    expect(governor.limit(1) == 0, "throttled 2x skips generated frames");
    uint32_t recoverySteps{0};
    for (uint32_t i = 0; i < 60; i++)
        recoverySteps += governor.observe(false, 1) ? 1 : 0;
    expect(governor.level() == 0 && recoverySteps == 1,
        "sixty calm frames restore one step");
    expect(governor.limit(1) == 1, "full budget returns after recovery");

    governor.reset();
    for (int i = 0; i < 3; i++)
        governor.observe(true, 3);
    expect(governor.level() == 1 && governor.limit(3) == 2,
        "4x drops from three to two inserted frames first");
    for (int i = 0; i < 6; i++)
        governor.observe(true, 3);
    expect(governor.level() == 3 && governor.limit(3) == 0,
        "sustained lateness reaches zero inserted frames");
    expect(governor.limit(2) == 0, "limit clamps when multiplier shrinks");
    governor.observe(false, 2);
    expect(governor.limit(2) == 0 && governor.level() <= 2,
        "level clamps to the current multiplier budget");

    governor.reset();
    governor.observe(true, 1);
    governor.observe(true, 1);
    governor.observe(false, 1);
    governor.observe(false, 1);
    expect(!governor.observe(true, 1),
        "calm frames decay partial late pressure");

    if (failures == 0)
        std::printf("pacing checks passed\n");
    return failures == 0 ? 0 : 1;
}
