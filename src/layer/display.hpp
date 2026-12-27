/* SPDX-License-Identifier: MIT */

#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace openfg_layer {

/// Current mode of one active display.
struct DisplayInfo {
    double refreshHz{};
    uint32_t width{};
    uint32_t height{};
    /// Connector name from sysfs, e.g. "DP-2".
    std::string connector;
    /// Read-only DRM VRR state: connector `vrr_capable` and CRTC
    /// `VRR_ENABLED` (`vrr_enabled` on some drivers). Both stay false when
    /// the properties are unavailable.
    bool vrrCapable{false};
    bool vrrEnabled{false};
    /// Internal DRM handles used to refresh the read-only VRR state later
    /// without redetecting the whole display.
    std::string card;
    uint32_t connectorId{};
    uint32_t crtcId{};
};

/// Re-read the read-only VRR properties for `info`. Returns false when DRM is
/// unavailable or the properties cannot be queried; the fields are left
/// unchanged in that case.
bool refreshDisplayVrr(DisplayInfo& info);

/// Best-effort display refresh detection for the frame-generation cap.
///
/// Reads the active connector/CRTC mode from DRM using sysfs and three ioctls,
/// so no libdrm dependency is needed. When `pciAddress` identifies a card,
/// only that card is scanned; otherwise every card is considered. A connector
/// whose mode matches `width`x`height` wins, otherwise the highest refresh
/// wins. `OPENFG_REFRESH` overrides the result (useful in sandboxes where the
/// DRM card nodes are not readable).
std::optional<DisplayInfo> queryDisplayRefresh(
    const std::string& pciAddress,
    uint32_t width,
    uint32_t height);

}
