/* SPDX-License-Identifier: MIT */

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace openfg::control {

/// Runtime overrides written by openfg-cli, openfg-osd or the tray.
///
/// The file is read live by the layer. Missing fields fall back to the
/// process configuration; `pid` selects the layer process (0 = all).
struct State {
    unsigned pid{0};
    /// Live window-pick activation: true starts generation for this pid,
    /// false suspends it, absent falls back to the config include/profile.
    std::optional<bool> attached;
    std::optional<bool> overlay;
    std::optional<bool> paused;
    std::optional<bool> benchmark;
    std::optional<unsigned> multiplier;
    std::optional<int> fillFps;
    std::optional<unsigned> targetFps;
    std::optional<int> maxPresentedFps;

    // Live layout overrides for the in-game diagnostic overlay.
    std::optional<std::string> overlayPosition;
    std::optional<unsigned> overlayMargin;
    std::optional<unsigned> overlayOpacity;
    std::optional<unsigned> overlaySize;
    std::optional<std::string> overlayFont;
    std::optional<std::string> overlayDetail;
    std::optional<std::string> overlayTheme;
    std::optional<bool> overlaySingleLine;
    std::optional<std::vector<std::string>> overlayItems;

    bool empty() const;
};

/// `$OPENFG_CONTROL`, else `$XDG_STATE_HOME/openfg/control`, else
/// `$HOME/.local/state/openfg/control`. The state directory is shared with
/// Steam/Proton containers; XDG_RUNTIME_DIR is private inside them.
std::filesystem::path defaultPath();

/// Parse the small key = value control format. Unknown keys are ignored so
/// newer writers do not break older layers; invalid values are an error.
bool parse(const std::string& text, State& state, std::string& error);

/// Serialize only the overrides that are set.
std::string serialize(const State& state);

/// Load `path`. Returns false when the file does not exist (not an error) or
/// cannot be parsed; `error` is only set on failure other than a missing file.
bool load(const std::filesystem::path& path, State& state,
          std::string* error = nullptr);

/// Replace `path` atomically, creating its parent directory if needed.
bool store(const std::filesystem::path& path, const State& state,
           std::string* error = nullptr);

/// Remove `path` if present.
bool clear(const std::filesystem::path& path, std::string* error = nullptr);

}
