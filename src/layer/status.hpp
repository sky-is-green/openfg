/* SPDX-License-Identifier: MIT */
#pragma once

#include <string>

namespace openfg_layer {

/// Current layer state written for the tray, openfg-osd and openfg-cli.
struct Status {
    std::string state{"idle"};
    unsigned multiplier{2};
    double appFps{0.0};
    double presentedFps{0.0};
    double overheadMs{0.0};
    bool overlay{false};
    bool paused{false};
    double fillFps{0.0};
    unsigned targetFps{0};
    int maxPresentedFps{0};
    std::string generator{"ffx"};
    bool performanceMode{false};
    bool vrrCapable{false};
    bool vrrEnabled{false};

    // Benchmark/telemetry recording (live rolling window while active).
    bool benchmark{false};
    std::string benchmarkCsv;
    std::string benchmarkJson;
    unsigned long long benchmarkSamples{0};
    double benchmarkAppFps{0.0};
    double benchmarkPresentedFps{0.0};
    double benchmarkP50Ms{0.0};
    double benchmarkP95Ms{0.0};
    double benchmarkP99Ms{0.0};
    double benchmarkLow1Fps{0.0};
    double benchmarkLow01Fps{0.0};
    double benchmarkJitterMs{0.0};
    double benchmarkOverheadMs{0.0};
    double benchmarkOverheadP95Ms{0.0};
};

/// Write the current layer state for the tray indicator and OSD.
///
/// Best effort: a missing runtime/state directory or a failed write is
/// ignored. The file is replaced atomically.
void writeStatus(const Status& status);

/// Remove status.json if it belongs to this process (used when detaching).
void clearStatus();

} // namespace openfg_layer
