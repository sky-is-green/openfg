/* SPDX-License-Identifier: MIT */

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace openfg::config {

/// In-game diagnostic overlay layout and appearance.
struct OverlayOptions {
    /// top-left, top-center, top-right, middle-left, middle-center,
    /// middle-right, bottom-left, bottom-center, bottom-right.
    std::string position{"bottom-left"};
    /// Pixel margin from the selected edge; 0 = automatic.
    unsigned margin{0};
    /// Whole-overlay opacity, 0..100 percent.
    unsigned opacity{90};
    /// Text scale 1..4; 0 = automatic (based on frame height).
    unsigned size{0};
    /// "pixel" (5x7) or "compact" (3x5).
    std::string font{"pixel"};
    /// "compact", "normal" or "detailed".
    std::string detail{"normal"};
    /// User theme id in the themes directory, explicit path, or "default".
    std::string theme{"default"};
    /// Join selected text items into one compact line.
    bool singleLine{false};
    /// One line each (or pipe-separated in single-line mode), in this order:
    /// fps, real_fps, gen_fps, frametime, p50, p95, p99, jitter, ratio, low1,
    /// low01, mode, state, fill, gate, overhead, graph.
    std::vector<std::string> items{"fps", "mode", "state"};

    bool operator==(const OverlayOptions&) const = default;
};

/// Effective layer configuration.
///
/// The file format is a deliberately small TOML subset: sections, string,
/// integer, float and boolean values, plus single-line arrays of strings. It
/// is exactly what `conf.toml` needs and nothing more, so the layer stays
/// dependency-free.
struct Config {
    /// Settings used when the current process matches a video player.
    struct Video {
        /// Extra player names beyond the built-in common player detection.
        std::vector<std::string> processes;
        unsigned multiplier{4};
        unsigned targetFps{0};
        bool performanceMode{false};
        /// Show the current frame on a detected scene cut instead of a blend.
        bool safe{true};
    };

    /// Defaults for the standalone `openfg-scaler` companion app. CLI flags
    /// override these values; model/gate paths are passed through as strings.
    /// Neural upscaling is experimental and opt-in: `neuralEnabled` must be
    /// true before the scaler will use a neural/hybrid filter from config.
    struct Scaler {
        /// "auto" prefers the patched Gamescope backend when available,
        /// "gamescope" forces it, "standalone" uses the PipeWire overlay.
        std::string backend{"auto"};
        bool neuralEnabled{false};
        std::string filter{"easu+rcas"};
        std::string preset{"balanced"};
        unsigned tileSize{16};
        float sharpness{4.0F};
        float detailGain{1.0F};
        float neuralSharpen{0.0F};
        float flickerWeight{0.0F};
        float maxNeuralArea{0.06F};
        std::string model;
        std::string gate;
    };

    bool enabled{false};
    std::string gpu{"auto"};
    bool crossGpu{false};
    unsigned multiplier{2};
    /// Fill generated frames up to this presented rate. 0 = off,
    /// -1 = detected display refresh, >0 = explicit target. The multiplier
    /// remains the upper bound on generated frames per real frame.
    double fillFps{0.0};
    /// Show the diagnostic overlay. Runtime can toggle it live.
    bool overlay{false};
    /// "auto" adds visible extra swapchain images on non-sRGB swapchains and
    /// hidden images (app-visible count unchanged) on sRGB swapchains.
    /// "always" exposes extra images on every swapchain and "never" leaves the
    /// app's count everywhere. Hidden images avoid the native Vulkan games
    /// (for example Path of Exile 2) that crash when their swapchain count
    /// or acquire indices change.
    std::string extraSwapchainImages{"auto"};
    /// "keep" leaves the application's present mode unchanged. "mailbox"
    /// replaces FIFO, FIFO_RELAXED or IMMEDIATE with MAILBOX when the surface
    /// supports it, so doubled presents are not throttled to every second
    /// refresh.
    std::string presentMode{"keep"};
    /// Do not generate while the measured source rate is below this floor.
    /// 0 = off. Useful for loading screens and heavily GPU-bound scenes.
    unsigned minSourceFps{0};
    /// Reduce inserted frames when generated work misses its fence more often
    /// than the display cadence allows, then recover after a calm period.
    bool latencyGovernor{false};
    /// Manual source-rate threshold generation starts below. 0 = off. The
    /// fill target or max_presented_fps / multiplier also gates when set.
    unsigned targetFps{0};
    /// Presented-frame cap. -1 = detected display refresh, 0 = off, >0 =
    /// explicit presents/s. Also clamps the fill target and otherwise sets the
    /// automatic source gate (cap / multiplier).
    int maxPresentedFps{0};
    /// Skip the full-resolution flow refinement (faster, softer edges).
    bool performanceMode{false};
    /// "ffx" (default), "flow", "blend", "hold" or "off" (instrument-only
    /// passthrough).
    std::string generator{"ffx"};
    /// "adaptive" waits out the threshold dwell; "capped" assumes the app is
    /// capped at refresh/multiplier and starts generating immediately.
    std::string pacing{"adaptive"};
    /// Enable present-id/wait instrumentation. It can make the compositor pace
    /// presents, so it is off by default.
    bool presentTiming{false};
    /// Record per-frame benchmark samples to CSV and a JSON summary.
    bool benchmark{false};
    /// Output path or prefix for benchmark files; empty = automatic state-dir
    /// path. A `.csv`/`.json` suffix selects the matching pair explicitly.
    std::string benchmarkPath;
    bool debug{false};
    /// Global shortcuts registered by openfg-tray. Qt key sequence syntax;
    /// an empty string disables that shortcut.
    struct Hotkeys {
        std::string toggleOverlay{"Meta+Shift+O"};
        std::string pauseGeneration{"Meta+Shift+G"};
        std::string toggleOsd{"Meta+Shift+F"};
    };
    Hotkeys hotkeys;
    Video video;
    Scaler scaler;
    /// Effective video-safe flag after applying `video` to this process.
    bool videoSafe{false};
    OverlayOptions overlayOptions;
};

struct LoadResult {
    Config config;
    std::filesystem::path path;
    bool found{false};
    /// True when `path` came from the per-process profile directory.
    bool profile{false};
    std::string error;
    std::vector<std::string> warnings;
};

/// `$OPENFG_CONFIG`, else `$XDG_CONFIG_HOME/openfg/conf.toml`, else
/// `$HOME/.config/openfg/conf.toml`.
std::filesystem::path defaultPath();

/// Parse a config file and apply `OPENFG_*` environment overrides. A missing
/// file is not an error; `result.found` is false and the defaults apply.
LoadResult load(const std::filesystem::path& path = {});

/// Parse TOML text (used by the loader and tests).
LoadResult parse(const std::string& text, const std::filesystem::path& path = {});

/// Validate an already-loaded config. Returns false and fills `error` on
/// invalid values (multiplier outside 2..4, empty GPU, bad pattern, ...).
bool validate(const Config& config, std::string& error);

/// Process-wide cached load, so the layer reads startup settings once. Errors
/// are reported through the result, not printed.
const LoadResult& processConfig();

/// Reload the effective process config from disk without changing the
/// process-wide cache. Used by the layer for live-changeable pacing/gate and
/// overlay fields when the user saves the config.
LoadResult reloadProcessConfig();

/// Best-effort names for the current process: native executable, argv[0] and
/// any `.exe` paths mapped by Wine/Proton.
std::vector<std::string> processNames();

/// True for common Vulkan-capable video players (mpv, VLC, ...).
bool isVideoPlayer(const std::string& name);

/// True when one of `names` is a built-in video player or matches the extra
/// `[video].processes` list.
bool matchesVideoProfile(const Config& config,
    const std::vector<std::string>& names);

/// True when one of `names` is recorded in
/// `$XDG_CONFIG_HOME/openfg/games.json`.
bool savedGameMatches(const std::vector<std::string>& names);

/// Per-game profile path matching one of `names` (case-insensitive
/// `<process>.toml`), or an empty path when none exists.
std::filesystem::path profilePathFor(const std::vector<std::string>& names);

/// Copy `config` and apply the `[video]` overrides if a player matches.
/// The returned config is what the layer should use.
Config withVideoProfile(const Config& config, const std::vector<std::string>& names);

/// Default file contents written by `openfg-cli init`.
std::string defaultFile();

/// Render the effective config as TOML (for `openfg-cli show`).
std::string toToml(const Config& config);

}
