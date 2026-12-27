/* SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace openfg::config {

/// Overlay palette loaded from a user theme file. Colors are 0xRRGGBBAA.
struct OverlayTheme {
    std::string name{"default"};
    uint32_t background{0x000000ff};
    uint32_t text{0xffffffff};
    uint32_t graph{0xffffffff};
};

struct OverlayThemeResult {
    OverlayTheme theme;
    std::string error;
};

/// `$OPENFG_THEMES_DIR`, else `$XDG_CONFIG_HOME/openfg/themes`, else
/// `$HOME/.config/openfg/themes`, else `/etc/openfg/themes`.
std::filesystem::path themesDir();

/// Neutral default palette (black translucent box, white text/graph).
OverlayTheme defaultOverlayTheme();

/// Parse `#RRGGBB` or `#RRGGBBAA` into 0xRRGGBBAA.
bool parseThemeColor(const std::string& text, uint32_t& color,
    std::string* error = nullptr);

/// Parse a small TOML-like theme file (optional `[theme]` section, string
/// values `name`, `background`, `text`, `graph`). Unknown keys are errors.
OverlayThemeResult parseOverlayTheme(const std::string& text,
    const std::string& fallbackName = "custom");

/// Load a user theme by id from themesDir() or by explicit path. Empty or
/// "default" returns the neutral default palette.
OverlayThemeResult loadOverlayTheme(const std::string& idOrPath);

/// List available user themes as `{id, display_name}` sorted by id. The
/// built-in default is not included.
std::vector<std::pair<std::string, std::string>> listOverlayThemes();

} // namespace openfg::config
