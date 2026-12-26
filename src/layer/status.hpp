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
};

/// Write the current layer state for the tray indicator and OSD.
///
/// Best effort: a missing runtime/state directory or a failed write is
/// ignored. The file is replaced atomically.
void writeStatus(const Status& status);

/// Remove status.json if it belongs to this process (used when detaching).
void clearStatus();

} // namespace openfg_layer
