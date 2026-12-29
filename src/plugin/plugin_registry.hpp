/* SPDX-License-Identifier: MIT */
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace openfg::plugin {

enum class Kind {
    Upscaler,
    Generator
};

struct Info {
    Kind kind{Kind::Upscaler};
    std::string id;
    std::string name;
    std::string version;
    std::string license;
    std::string description;
    unsigned abi{1};
    unsigned scale{}; // Upscaler: 0 = arbitrary output, otherwise 2..4
    bool hdr{false};
    std::filesystem::path directory;
    std::filesystem::path manifest;
    std::filesystem::path library;
};

/// $OPENFG_PLUGINS_DIR, else $XDG_DATA_HOME/openfg/plugins, else
/// $HOME/.local/share/openfg/plugins.
std::filesystem::path pluginsDir();

/// True for an id that is safe as a single directory name.
bool validId(std::string_view id);

/// Parse a manifest from `directory/openfg-plugin.json`. The manifest id must
/// match the directory name and the library must resolve inside it.
bool parseManifest(
    const std::filesystem::path& manifest,
    Kind expectedKind,
    Info& out,
    std::string& error
);

/// Find an installed plugin of `kind` by manifest id.
bool findPlugin(
    Kind kind,
    const std::string& id,
    Info& out,
    std::string& error
);

/// List valid installed plugins of `kind`. Invalid directories are reported
/// through `errors` when non-null.
std::vector<Info> listPlugins(
    Kind kind,
    std::vector<std::string>* errors = nullptr
);

const char* kindName(Kind kind);
const char* kindDirectory(Kind kind);

} // namespace openfg::plugin
