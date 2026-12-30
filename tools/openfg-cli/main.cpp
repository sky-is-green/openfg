/* SPDX-License-Identifier: MIT */

#include "config/config.hpp"
#include "config/theme.hpp"
#include "control/control.hpp"
#include "plugin/plugin_registry.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

#ifndef OPENFG_VERSION
#define OPENFG_VERSION "0.1.0-preview1"
#endif

namespace {

    void usage() {
        std::fprintf(stderr,
            "usage: openfg-cli <command> [options/path]  (OpenFG %s)\n"
            "\n"
            "  validate [path]  check the config file (default: %s)\n"
            "  show [path]      print the effective settings and matches\n"
            "  test <name>...   check saved-game, video and profile matching\n"
            "  status [--json]  show the live layer status (or raw JSON)\n"
            "  themes [path|check ID_OR_PATH]\n"
            "                   list user overlay themes, print the themes\n"
            "                   folder, or validate a theme file/id\n"
            "  plugins [list [upscaler|generator]|validate|install PATH|path]\n"
            "                   list/validate/import external framework plugins\n"
            "  path             print the config path\n"
            "  init [--force]   write the default config file\n"
            "  ui [--plain] [--no-clear]\n"
            "                   open the interactive terminal control panel\n"
            "  --version        print the OpenFG version\n"
            "\n"
            "Runtime control (live, without restarting the game):\n"
            "  control show\n"
            "  control [--pid PID] <setting> <value>\n"
            "  control [--pid PID] attach|detach\n"
            "  control [--pid PID] toggle-overlay|toggle-pause|toggle-benchmark\n"
            "  control [--pid PID] benchmark on|off\n"
            "  control [--pid PID] overlay-position POSITION\n"
            "  control [--pid PID] overlay-margin N | overlay-opacity N\n"
            "  control [--pid PID] overlay-size 0..4\n"
            "  control [--pid PID] overlay-font pixel|compact\n"
            "  control [--pid PID] overlay-detail compact|normal|detailed\n"
            "  control [--pid PID] overlay-theme NAME_OR_PATH\n"
            "  control [--pid PID] overlay-single-line on|off\n"
            "  control [--pid PID] overlay-items ITEM,ITEM,...\n"
            "  control [--pid PID] overlay-reset\n"
            "  control [--pid PID | --all] reset\n"
            "  settings: overlay on|off, pause on|off, benchmark on|off,\n"
            "            multiplier 2|3|4, fill-fps -1|0|N, target-fps N,\n"
            "            max-presented-fps -1|0|N\n"
            "  overlay-position: top/middle/bottom + left/center/right\n"
            "  overlay-items: fps, real_fps, gen_fps, frametime, p99, low1,\n"
            "                 low01, mode, state, fill, gate, overhead, graph\n"
            "\n"
            "OPENFG_CONFIG overrides the path. OPENFG_* environment variables\n"
            "override individual settings.\n",
            OPENFG_VERSION, openfg::config::defaultPath().c_str());
    }

    std::string join(const std::vector<std::string>& values) {
        std::string result;
        for (size_t i = 0; i < values.size(); i++) {
            if (i)
                result += ", ";
            result += values[i];
        }
        return result;
    }

    int validate(const std::filesystem::path& path) {
        const auto result = openfg::config::load(path);
        for (const auto& warning : result.warnings)
            std::fprintf(stderr, "warning: %s\n", warning.c_str());

        if (!result.found) {
            std::printf("no config at %s; defaults are valid\n", result.path.c_str());
            return 0;
        }
        if (!result.error.empty()) {
            std::fprintf(stderr, "error: %s\n", result.error.c_str());
            return 1;
        }
        std::printf("ok: %s\n", result.path.c_str());
        return 0;
    }

    int testNames(const std::vector<std::string>& names) {
        const auto result = openfg::config::load();
        for (const auto& warning : result.warnings)
            std::fprintf(stderr, "warning: %s\n", warning.c_str());
        if (!result.error.empty()) {
            std::fprintf(stderr, "error: %s\n", result.error.c_str());
            return 1;
        }
        bool failed{false};
        for (const auto& name : names) {
            const auto profile = openfg::config::profilePathFor({ name });
            const bool video = openfg::config::matchesVideoProfile(
                result.config, { name });
            const bool saved = openfg::config::savedGameMatches({ name });
            const bool matches = video || saved || !profile.empty();
            const auto baseEffective = openfg::config::withVideoProfile(
                result.config, { name });
            std::printf("%s: %s", name.c_str(), matches ? "yes" : "no");
            if (!profile.empty()) {
                const auto loaded = openfg::config::load(profile);
                if (!loaded.error.empty()) {
                    std::printf(" (profile %s INVALID: %s)\n",
                        profile.filename().c_str(), loaded.error.c_str());
                    failed = true;
                    continue;
                }
                const bool profileVideo = openfg::config::matchesVideoProfile(
                    loaded.config, { name });
                const auto effective = openfg::config::withVideoProfile(
                    loaded.config, { name });
                std::printf(" (profile %s: %ux%s%s%s)\n",
                    profile.filename().c_str(), effective.multiplier,
                    profileVideo ? ", video" : "",
                    effective.videoSafe ? ", safe" : "",
                    effective.enabled ? "" : ", enabled = false");
            } else if (matches && baseEffective.videoSafe)
                std::printf(" (video profile: %ux, safe)",
                    baseEffective.multiplier);
            else if (video)
                std::printf(" (%ux)", baseEffective.multiplier);
            else if (saved)
                std::printf(" (saved game)");
            if (profile.empty())
                std::printf("\n");
        }
        return failed ? 1 : 0;
    }

    int show(const std::filesystem::path& path) {
        const auto result = openfg::config::load(path);
        for (const auto& warning : result.warnings)
            std::fprintf(stderr, "warning: %s\n", warning.c_str());
        if (!result.error.empty()) {
            std::fprintf(stderr, "error: %s\n", result.error.c_str());
            return 1;
        }

        std::printf("# source: %s%s\n",
            result.path.c_str(), result.found ? "" : " (missing, defaults)");
        const std::string toml = openfg::config::toToml(result.config);
        std::fwrite(toml.data(), 1, toml.size(), stdout);
        if (result.found)
            std::printf("\n# config: %s\n", result.path.c_str());

        const auto names = openfg::config::processNames();
        const auto profile = openfg::config::profilePathFor(names);
        std::printf("\n# process names: %s\n", join(names).c_str());
        std::printf("# profile match: %s\n",
            profile.empty() ? "none" : profile.c_str());
        const bool video = openfg::config::matchesVideoProfile(
            result.config, names);
        const bool saved = openfg::config::savedGameMatches(names);
        std::printf("# saved game: %s\n", saved ? "yes" : "no");
        std::printf("# video profile: %s\n", video ? "yes" : "no");
        std::printf("# auto-start match: %s\n",
            (video || saved || !profile.empty()) ? "yes" : "no");
        const auto effective = openfg::config::withVideoProfile(
            result.config, names);
        std::string presentedCap{"off"};
        if (effective.maxPresentedFps < 0)
            presentedCap = "auto (display refresh)";
        else if (effective.maxPresentedFps > 0)
            presentedCap = std::to_string(effective.maxPresentedFps) + " fps";
        std::string fill{"off"};
        if (effective.fillFps < 0)
            fill = "auto (display refresh)";
        else if (effective.fillFps > 0)
            fill = std::to_string(
                static_cast<long long>(std::llround(effective.fillFps))) +
                " fps";
        std::printf("# effective: %ux, pacing %s, fill %s, target %u fps, "
            "max presented %s, performance %s, safe %s, overlay %s\n",
            effective.multiplier, effective.pacing.c_str(), fill.c_str(),
            effective.targetFps, presentedCap.c_str(),
            effective.performanceMode ? "yes" : "no",
            effective.videoSafe ? "yes" : "no",
            effective.overlay ? "on" : "off");
        return 0;
    }

    int init(const std::filesystem::path& path, bool force) {
        std::error_code ec;
        if (!force && std::filesystem::exists(path, ec)) {
            std::fprintf(stderr, "error: %s already exists (use --force to replace)\n",
                path.c_str());
            return 1;
        }
        if (path.has_parent_path())
            std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            std::fprintf(stderr, "error: cannot create %s: %s\n",
                path.parent_path().c_str(), ec.message().c_str());
            return 1;
        }

        std::ofstream file(path, std::ios::trunc);
        if (!file.is_open()) {
            std::fprintf(stderr, "error: cannot write %s\n", path.c_str());
            return 1;
        }
        file << openfg::config::defaultFile();
        if (!file.good()) {
            std::fprintf(stderr, "error: failed writing %s\n", path.c_str());
            return 1;
        }
        std::printf("wrote %s\n", path.c_str());
        return 0;
    }

    // ---- runtime control -------------------------------------------------

    std::filesystem::path statusPath() {
        if (const char* state = std::getenv("XDG_STATE_HOME"); state && *state)
            return std::filesystem::path(state) / "openfg" / "status.json";
        if (const char* home = std::getenv("HOME"); home && *home)
            return std::filesystem::path(home) / ".local" / "state" /
                "openfg" / "status.json";
        return "/tmp/openfg-status.json";
    }

    std::string readFile(const std::filesystem::path& path) {
        std::ifstream file(path);
        if (!file.is_open())
            return {};
        std::ostringstream contents;
        contents << file.rdbuf();
        return contents.str();
    }

    /// Minimal field reader for the flat JSON written by the layer.
    std::string jsonField(const std::string& text, const std::string& key) {
        const std::string needle = "\"" + key + "\"";
        size_t position = text.find(needle);
        if (position == std::string::npos)
            return {};
        position = text.find(':', position + needle.size());
        if (position == std::string::npos)
            return {};
        position++;
        while (position < text.size() &&
               (text[position] == ' ' || text[position] == '\t'))
            position++;
        if (position >= text.size())
            return {};
        if (text[position] == '"') {
            position++;
            const size_t end = text.find('"', position);
            if (end == std::string::npos)
                return {};
            return text.substr(position, end - position);
        }
        const size_t end = text.find_first_of(",\r\n", position);
        if (end == std::string::npos)
            return {};
        return text.substr(position, end - position);
    }

    struct ActiveStatus {
        unsigned pid{0};
        std::string text;
        bool fresh{false};
    };

    ActiveStatus readActiveStatus() {
        ActiveStatus result;
        result.text = readFile(statusPath());
        if (result.text.empty())
            return result;
        const std::string pid = jsonField(result.text, "pid");
        const std::string updated = jsonField(result.text, "updated");
        if (pid.empty())
            return result;
        result.pid = static_cast<unsigned>(std::strtoul(pid.c_str(), nullptr, 10));
        if (!updated.empty()) {
            const long long stamp = std::strtoll(updated.c_str(), nullptr, 10);
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            result.fresh = now - stamp <= 8000;
        }
        return result;
    }

    long long jsonInt(const std::string& text, const std::string& key,
                      long long fallback = 0) {
        const std::string field = jsonField(text, key);
        if (field.empty())
            return fallback;
        char* end{};
        const long long value = std::strtoll(field.c_str(), &end, 10);
        return end && *end == '\0' ? value : fallback;
    }

    double jsonDouble(const std::string& text, const std::string& key,
                      double fallback = 0.0) {
        const std::string field = jsonField(text, key);
        if (field.empty())
            return fallback;
        char* end{};
        const double value = std::strtod(field.c_str(), &end);
        return end && *end == '\0' ? value : fallback;
    }

    bool jsonBool(const std::string& text, const std::string& key) {
        return jsonField(text, key) == "true";
    }

    std::string formatRateCap(int value) {
        if (value < 0)
            return "auto (display refresh)";
        if (value == 0)
            return "off";
        return std::to_string(value) + " fps";
    }

    int statusCommand(const std::vector<std::string>& args) {
        bool json{false};
        for (const auto& arg : args) {
            if (arg == "--json")
                json = true;
            else {
                usage();
                return 2;
            }
        }
        const auto path = statusPath();
        const std::string text = readFile(path);
        if (text.empty()) {
            if (json)
                std::printf("{}\n");
            else
                std::printf("no active game (no status at %s)\n",
                    path.c_str());
            return 0;
        }
        if (json) {
            std::fwrite(text.data(), 1, text.size(), stdout);
            if (text.back() != '\n')
                std::printf("\n");
            return 0;
        }
        const auto active = readActiveStatus();
        if (!active.pid) {
            std::printf("no active game (status at %s has no pid)\n",
                path.c_str());
            return 0;
        }
        const std::string process = jsonField(text, "process");
        std::string state = jsonField(text, "state");
        if (state.empty())
            state = "idle";
        const bool paused = jsonBool(text, "paused") || state == "paused";
        const double appFps = jsonDouble(text, "app_fps");
        const double presentedFps = jsonDouble(text, "presented_fps");
        const double overhead = jsonDouble(text, "overhead_ms");
        const long long multiplier = jsonInt(text, "multiplier", 2);
        const long long fill = jsonInt(text, "fill_fps", 0);
        const long long target = jsonInt(text, "target_fps", 0);
        const long long cap = jsonInt(text, "max_presented_fps", 0);
        const std::string generator = jsonField(text, "generator");
        const bool performance = jsonBool(text, "performance_mode");
        const bool vrrCapable = jsonBool(text, "vrr_capable");
        const bool vrrEnabled = jsonBool(text, "vrr_enabled");
        const bool overlay = jsonBool(text, "overlay");
        const bool benchmark = jsonBool(text, "benchmark");
        std::printf("process  : %s (pid %u%s)\n",
            process.empty() ? "unknown" : process.c_str(), active.pid,
            active.fresh ? "" : ", stale");
        std::printf("state    : %s%s\n", state.c_str(),
            paused ? " (paused)" : "");
        std::printf("fps      : %.1f app -> %.1f presented "
            "(%.2f ms overhead)\n", appFps, presentedFps, overhead);
        std::string fillText{"off"};
        if (fill < 0)
            fillText = "auto (display refresh)";
        else if (fill > 0)
            fillText = std::to_string(fill) + " fps";
        std::printf("mode     : %lldx %s, %s, fill %s, target %lld fps, "
            "max presented %s\n", multiplier,
            generator.empty() ? "ffx" : generator.c_str(),
            performance ? "half-res" : "full-res", fillText.c_str(), target,
            formatRateCap(static_cast<int>(cap)).c_str());
        std::printf("VRR      : %s\n",
            vrrEnabled ? "active" : (vrrCapable ? "capable" : "not capable"));
        std::printf("overlay  : %s\n", overlay ? "on" : "off");
        std::printf("benchmark: %s\n", benchmark ? "recording" : "off");
        if (benchmark) {
            std::printf("  samples: %lld  app %.1f fps -> %.1f presented\n",
                jsonInt(text, "benchmark_samples"),
                jsonDouble(text, "benchmark_app_fps"),
                jsonDouble(text, "benchmark_presented_fps"));
            std::printf("  frames : p50 %.2f ms / p95 %.2f ms / p99 %.2f ms\n",
                jsonDouble(text, "benchmark_p50_ms"),
                jsonDouble(text, "benchmark_p95_ms"),
                jsonDouble(text, "benchmark_p99_ms"));
            std::printf("  lows   : 1%% %.1f fps / 0.1%% %.1f fps, "
                "jitter %.2f ms\n",
                jsonDouble(text, "benchmark_low1_fps"),
                jsonDouble(text, "benchmark_low01_fps"),
                jsonDouble(text, "benchmark_jitter_ms"));
            std::printf("  overhead: %.2f ms (p95 %.2f ms)\n",
                jsonDouble(text, "benchmark_overhead_ms"),
                jsonDouble(text, "benchmark_overhead_p95_ms"));
            const auto csv = jsonField(text, "benchmark_csv");
            const auto summary = jsonField(text, "benchmark_json");
            if (!csv.empty())
                std::printf("  CSV    : %s\n", csv.c_str());
            if (!summary.empty())
                std::printf("  summary: %s\n", summary.c_str());
        }
        std::printf("# status: %s\n", path.c_str());
        return 0;
    }

    std::string themeColor(uint32_t color) {
        char buffer[16]{};
        std::snprintf(buffer, sizeof(buffer), "#%08x", color);
        return buffer;
    }

    int themesCommand(const std::vector<std::string>& args) {
        if (args.empty()) {
            const auto directory = openfg::config::themesDir();
            std::printf("default\tDefault (neutral)\n");
            const auto themes = openfg::config::listOverlayThemes();
            for (const auto& [id, name] : themes)
                std::printf("%s\t%s\n", id.c_str(), name.c_str());
            if (themes.empty())
                std::printf("# no user themes in %s\n", directory.c_str());
            else
                std::printf("# themes: %s\n", directory.c_str());
            return 0;
        }
        if (args.size() == 1 && args[0] == "path") {
            std::printf("%s\n", openfg::config::themesDir().c_str());
            return 0;
        }
        if (args.size() == 2 && args[0] == "check") {
            const auto result = openfg::config::loadOverlayTheme(args[1]);
            if (!result.error.empty()) {
                std::fprintf(stderr, "error: %s\n", result.error.c_str());
                return 1;
            }
            std::printf("ok: %s (background %s, text %s, graph %s)\n",
                result.theme.name.c_str(),
                themeColor(result.theme.background).c_str(),
                themeColor(result.theme.text).c_str(),
                themeColor(result.theme.graph).c_str());
            return 0;
        }
        usage();
        return 2;
    }

    int pluginsCommand(const std::vector<std::string>& args) {
        using namespace openfg::plugin;
        const auto printPlugin = [](const Info& info) {
            std::printf("%s\t%s\t%s\t%s\t%s\n",
                kindName(info.kind), info.id.c_str(), info.name.c_str(),
                info.version.c_str(),
                info.kind == Kind::Upscaler
                    ? (info.scale ? (std::to_string(info.scale) + "x").c_str()
                                  : "any-scale")
                    : (info.hdr ? "hdr" : "sdr"));
        };
        if (args.empty() || args[0] == "list") {
            if (args.size() > 2) {
                usage();
                return 2;
            }
            std::vector<Kind> kinds{Kind::Upscaler, Kind::Generator};
            if (args.size() == 2) {
                if (args[1] == "upscaler")
                    kinds = {Kind::Upscaler};
                else if (args[1] == "generator")
                    kinds = {Kind::Generator};
                else {
                    std::fprintf(stderr,
                        "error: plugin kind must be upscaler or generator\n");
                    return 2;
                }
            }
            for (const Kind kind : kinds) {
                std::vector<std::string> errors;
                const auto plugins = listPlugins(kind, &errors);
                for (const auto& info : plugins)
                    printPlugin(info);
                for (const auto& error : errors)
                    std::fprintf(stderr, "warning: %s\n", error.c_str());
            }
            if (args.empty() || args.size() == 1) {
                const bool any = !listPlugins(Kind::Upscaler).empty() ||
                    !listPlugins(Kind::Generator).empty();
                if (!any)
                    std::printf("# no external plugins in %s\n",
                        pluginsDir().c_str());
                else
                    std::printf("# plugins: %s\n", pluginsDir().c_str());
            }
            return 0;
        }
        if (args[0] == "path" && args.size() == 1) {
            std::printf("%s\n", pluginsDir().c_str());
            return 0;
        }
        if (args[0] == "validate" && args.size() == 1) {
            bool failed{false};
            for (const Kind kind : {Kind::Upscaler, Kind::Generator}) {
                std::vector<std::string> errors;
                const auto plugins = listPlugins(kind, &errors);
                for (const auto& info : plugins)
                    std::printf("ok: %s plugin '%s'\n",
                        kindName(info.kind), info.id.c_str());
                for (const auto& error : errors) {
                    failed = true;
                    std::fprintf(stderr, "error: %s\n", error.c_str());
                }
            }
            if (!failed)
                std::printf("ok: %s\n", pluginsDir().c_str());
            return failed ? 1 : 0;
        }
        if (args[0] == "install" && (args.size() == 2 || args.size() == 3)) {
            const bool force = args.size() == 3 && args[2] == "--force";
            if (args.size() == 3 && !force) {
                usage();
                return 2;
            }
            const std::filesystem::path source = args[1];
            const auto manifest = source / "openfg-plugin.json";
            Info probe;
            std::string error;
            // Detect the kind from the manifest without requiring the source
            // folder name to match yet.
            // Try both expected kinds; parseManifest reports a helpful error
            // when the folder/id or kind is wrong.
            bool found{false};
            std::string firstError;
            for (const Kind kind : {Kind::Upscaler, Kind::Generator}) {
                std::string attemptError;
                Info attempt;
                if (parseManifest(manifest, kind, attempt, attemptError)) {
                    probe = std::move(attempt);
                    found = true;
                    break;
                }
                if (firstError.empty())
                    firstError = attemptError;
                if (attemptError.find("expected a ") == std::string::npos) {
                    firstError = attemptError;
                    error = attemptError;
                }
            }
            if (!found) {
                std::fprintf(stderr, "error: %s\n", error.c_str());
                return 1;
            }
            const auto target = pluginsDir() / kindDirectory(probe.kind) /
                probe.id;
            std::error_code ec;
            if (std::filesystem::exists(target, ec)) {
                if (!force) {
                    std::fprintf(stderr,
                        "error: plugin '%s' already installed at %s "
                        "(use --force to replace)\n",
                        probe.id.c_str(), target.c_str());
                    return 1;
                }
                std::filesystem::remove_all(target, ec);
            }
            std::filesystem::create_directories(target.parent_path(), ec);
            std::filesystem::copy(source, target,
                std::filesystem::copy_options::recursive |
                std::filesystem::copy_options::copy_symlinks, ec);
            if (ec) {
                std::fprintf(stderr, "error: cannot install plugin: %s\n",
                    ec.message().c_str());
                return 1;
            }
            std::printf("installed %s plugin '%s' at %s\n",
                kindName(probe.kind), probe.id.c_str(), target.c_str());
            return 0;
        }
        usage();
        return 2;
    }

    int uiCommand(const std::vector<std::string>& args) {
        std::vector<std::string> candidates;
        if (const char* overridePath = std::getenv("OPENFG_CLI_UI");
            overridePath && *overridePath)
            candidates.emplace_back(overridePath);

        std::error_code ec;
        const auto self = std::filesystem::read_symlink(
            "/proc/self/exe", ec);
        if (!ec && self.has_parent_path()) {
            const auto dir = self.parent_path();
            candidates.push_back((dir / "openfg-cli-ui").string());
            candidates.push_back((dir / "openfg-cli-ui.py").string());
            candidates.push_back(
                (dir / ".." / "gui" / "openfg-cli-ui.py").string());
            candidates.push_back(
                (dir / ".." / "share" / "openfg" / "gui" /
                 "openfg-cli-ui.py").string());
        }
        if (const char* home = std::getenv("HOME"); home && *home) {
            candidates.push_back(
                (std::filesystem::path(home) / ".local" / "share" /
                 "openfg" / "gui" / "openfg-cli-ui.py").string());
        }

        auto tryExec = [](const std::vector<std::string>& command) {
            std::vector<char*> argv;
            argv.reserve(command.size() + 1);
            for (const auto& part : command)
                argv.push_back(const_cast<char*>(part.c_str()));
            argv.push_back(nullptr);
            if (command.front().find('/') != std::string::npos)
                execv(command.front().c_str(), argv.data());
            else
                execvp(command.front().c_str(), argv.data());
        };

        for (const auto& candidate : candidates) {
            std::error_code existsError;
            if (!std::filesystem::is_regular_file(candidate, existsError))
                continue;
            if (::access(candidate.c_str(), X_OK) == 0) {
                std::vector<std::string> command{candidate};
                command.insert(command.end(), args.begin(), args.end());
                tryExec(command);
            }
            std::vector<std::string> command{"python3", candidate};
            command.insert(command.end(), args.begin(), args.end());
            tryExec(command);
        }

        std::vector<std::string> wrapper{"openfg-cli-ui"};
        wrapper.insert(wrapper.end(), args.begin(), args.end());
        tryExec(wrapper);
        std::fprintf(stderr,
            "error: CLI UI helper not found; install the GUI helpers "
            "(scripts/install-local.sh) or set OPENFG_CLI_UI\n");
        return 1;
    }

    bool parseOnOff(const std::string& text, bool& value) {
        if (text == "on" || text == "true" || text == "1" || text == "yes") {
            value = true;
            return true;
        }
        if (text == "off" || text == "false" || text == "0" || text == "no") {
            value = false;
            return true;
        }
        return false;
    }

    bool parseUnsigned(const std::string& text, unsigned& value) {
        if (text.empty())
            return false;
        char* end{};
        const unsigned long parsed = std::strtoul(text.c_str(), &end, 10);
        if (!end || *end != '\0' || parsed > 4294967295UL)
            return false;
        value = static_cast<unsigned>(parsed);
        return true;
    }

    bool loadControl(openfg::control::State& state, std::string& error) {
        const auto path = openfg::control::defaultPath();
        if (openfg::control::load(path, state, &error))
            return true;
        if (!error.empty())
            return false;
        state = {};
        return true;
    }

    int controlShow() {
        const auto path = openfg::control::defaultPath();
        openfg::control::State state;
        std::string error;
        if (!loadControl(state, error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        const auto status = readActiveStatus();
        if (status.pid)
            std::printf("active pid: %u%s\n", status.pid,
                status.fresh ? "" : " (stale)");
        else
            std::printf("active pid: none\n");
        if (state.empty() && state.pid == 0) {
            std::printf("no runtime overrides at %s\n", path.c_str());
            return 0;
        }
        std::printf("# control: %s\n", path.c_str());
        const std::string text = openfg::control::serialize(state);
        std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }

    int controlCommand(std::vector<std::string> args) {
        std::optional<unsigned> explicitPid;
        bool all{false};
        std::vector<std::string> rest;
        for (size_t i = 0; i < args.size(); i++) {
            if (args[i] == "--pid") {
                if (i + 1 >= args.size()) {
                    std::fprintf(stderr, "error: --pid needs a value\n");
                    return 2;
                }
                unsigned pid{};
                if (!parseUnsigned(args[i + 1], pid)) {
                    std::fprintf(stderr, "error: invalid pid '%s'\n",
                        args[i + 1].c_str());
                    return 2;
                }
                explicitPid = pid;
                i++;
            } else if (args[i] == "--all") {
                all = true;
            } else {
                rest.push_back(args[i]);
            }
        }
        if (rest.empty()) {
            usage();
            return 2;
        }
        const std::string action = rest[0];

        if (action == "show") {
            if (rest.size() != 1) {
                usage();
                return 2;
            }
            return controlShow();
        }

        const auto status = readActiveStatus();
        const unsigned targetPid = explicitPid.value_or(
            (status.fresh ? status.pid : 0));
        if (action == "reset") {
            if (rest.size() != 1) {
                usage();
                return 2;
            }
            const auto path = openfg::control::defaultPath();
            openfg::control::State state;
            std::string error;
            if (!loadControl(state, error)) {
                std::fprintf(stderr, "error: %s\n", error.c_str());
                return 1;
            }
            if (!all && targetPid != 0 && state.pid != 0 &&
                state.pid != targetPid) {
                std::fprintf(stderr,
                    "error: control targets pid %u, not %u (use --all)\n",
                    state.pid, targetPid);
                return 1;
            }
            if (!all && targetPid == 0 && !state.empty()) {
                std::fprintf(stderr,
                    "error: no active layer process (use --pid PID or --all)\n");
                return 1;
            }
            if (!openfg::control::clear(path, &error)) {
                std::fprintf(stderr, "error: %s\n", error.c_str());
                return 1;
            }
            std::printf("cleared runtime overrides\n");
            return 0;
        }

        if (targetPid == 0) {
            std::fprintf(stderr,
                "error: no active layer process (use --pid PID)\n");
            return 1;
        }

        openfg::control::State state;
        std::string error;
        if (!loadControl(state, error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        if (state.pid != targetPid) {
            state = {};
            state.pid = targetPid;
        }

        auto parseValue = [&](bool& value, const char* name) -> bool {
            if (rest.size() != 2 || !parseOnOff(rest[1], value)) {
                std::fprintf(stderr, "error: %s needs on or off\n", name);
                return false;
            }
            return true;
        };

        if (action == "overlay" || action == "pause" ||
            action == "benchmark") {
            bool value{};
            if (!parseValue(value, action.c_str()))
                return 2;
            if (action == "overlay")
                state.overlay = value;
            else if (action == "pause")
                state.paused = value;
            else
                state.benchmark = value;
        } else if (action == "pause-generation") {
            bool value{};
            if (!parseValue(value, "pause-generation"))
                return 2;
            state.paused = value;
        } else if (action == "toggle-overlay" || action == "toggle-pause" ||
                   action == "toggle-benchmark") {
            if (rest.size() != 1) {
                usage();
                return 2;
            }
            const bool isOverlay = action == "toggle-overlay";
            const bool isPause = action == "toggle-pause";
            const std::string key = isOverlay ? "overlay"
                : (isPause ? "paused" : "benchmark");
            bool current{};
            const auto& field = isOverlay ? state.overlay
                : (isPause ? state.paused : state.benchmark);
            if (field) {
                current = *field;
            } else if (status.pid == targetPid) {
                const std::string text = jsonField(status.text, key);
                parseOnOff(text, current);
            }
            if (isOverlay)
                state.overlay = !current;
            else if (isPause)
                state.paused = !current;
            else
                state.benchmark = !current;
        } else if (action == "attach" || action == "detach") {
            if (rest.size() != 1) {
                usage();
                return 2;
            }
            state.attached = action == "attach";
        } else if (action == "overlay-position") {
            if (rest.size() != 2) {
                usage();
                return 2;
            }
            static const std::vector<std::string> positions{
                "top-left", "top-center", "top-right",
                "middle-left", "middle-center", "middle-right",
                "bottom-left", "bottom-center", "bottom-right"
            };
            if (std::find(positions.begin(), positions.end(), rest[1]) ==
                positions.end()) {
                std::fprintf(stderr,
                    "error: overlay-position must be top/middle/bottom + "
                    "left/center/right\n");
                return 2;
            }
            state.overlayPosition = rest[1];
        } else if (action == "overlay-margin" ||
                   action == "overlay-opacity" ||
                   action == "overlay-size") {
            if (rest.size() != 2) {
                usage();
                return 2;
            }
            char* end{};
            const long parsed = std::strtol(rest[1].c_str(), &end, 10);
            const long maximum = action == "overlay-margin" ? 512
                : action == "overlay-opacity" ? 100 : 4;
            if (!end || *end != '\0' || parsed < 0 || parsed > maximum) {
                std::fprintf(stderr, "error: %s must be between 0 and %ld\n",
                    action.c_str(), maximum);
                return 2;
            }
            if (action == "overlay-margin")
                state.overlayMargin = static_cast<unsigned>(parsed);
            else if (action == "overlay-opacity")
                state.overlayOpacity = static_cast<unsigned>(parsed);
            else
                state.overlaySize = static_cast<unsigned>(parsed);
        } else if (action == "overlay-font") {
            if (rest.size() != 2 ||
                (rest[1] != "pixel" && rest[1] != "compact")) {
                std::fprintf(stderr,
                    "error: overlay-font must be pixel or compact\n");
                return 2;
            }
            state.overlayFont = rest[1];
        } else if (action == "overlay-detail") {
            if (rest.size() != 2 ||
                (rest[1] != "compact" && rest[1] != "normal" &&
                 rest[1] != "detailed")) {
                std::fprintf(stderr,
                    "error: overlay-detail must be compact, normal or "
                    "detailed\n");
                return 2;
            }
            state.overlayDetail = rest[1];
        } else if (action == "overlay-theme") {
            if (rest.size() != 2 || rest[1].empty() ||
                rest[1].size() > 256 ||
                rest[1].find_first_of("\r\n") != std::string::npos) {
                std::fprintf(stderr,
                    "error: overlay-theme needs a single-line name or path\n");
                return 2;
            }
            state.overlayTheme = rest[1];
        } else if (action == "overlay-single-line") {
            bool value{};
            if (!parseValue(value, "overlay-single-line"))
                return 2;
            state.overlaySingleLine = value;
        } else if (action == "overlay-items") {
            if (rest.size() != 2) {
                usage();
                return 2;
            }
            static const std::vector<std::string> allowed{
                "fps", "real_fps", "gen_fps", "frametime", "p99", "low1",
                "low01", "mode", "state", "fill", "gate", "overhead", "graph"
            };
            std::vector<std::string> items;
            std::stringstream stream(rest[1]);
            std::string item;
            while (std::getline(stream, item, ',')) {
                const size_t first = item.find_first_not_of(" \t");
                const size_t last = item.find_last_not_of(" \t");
                if (first == std::string::npos) {
                    std::fprintf(stderr,
                        "error: overlay-items contains an empty item\n");
                    return 2;
                }
                item = item.substr(first, last - first + 1);
                if (std::find(allowed.begin(), allowed.end(), item) ==
                    allowed.end()) {
                    std::fprintf(stderr,
                        "error: unknown overlay item '%s'\n", item.c_str());
                    return 2;
                }
                items.push_back(item);
            }
            if (items.empty()) {
                std::fprintf(stderr,
                    "error: overlay-items needs at least one item\n");
                return 2;
            }
            state.overlayItems = std::move(items);
        } else if (action == "overlay-reset") {
            if (rest.size() != 1) {
                usage();
                return 2;
            }
            state.overlayPosition.reset();
            state.overlayMargin.reset();
            state.overlayOpacity.reset();
            state.overlaySize.reset();
            state.overlayFont.reset();
            state.overlayDetail.reset();
            state.overlayTheme.reset();
            state.overlaySingleLine.reset();
            state.overlayItems.reset();
        } else if (action == "multiplier") {
            unsigned value{};
            if (rest.size() != 2 || !parseUnsigned(rest[1], value) ||
                value < 2 || value > 4) {
                std::fprintf(stderr,
                    "error: multiplier must be 2, 3 or 4\n");
                return 2;
            }
            state.multiplier = value;
        } else if (action == "fill-fps" || action == "target-fps") {
            if (rest.size() != 2) {
                usage();
                return 2;
            }
            const int minimum = action == "fill-fps" ? -1 : 0;
            char* end{};
            const long parsed = std::strtol(rest[1].c_str(), &end, 10);
            if (!end || *end != '\0' || parsed < minimum || parsed > 1000) {
                std::fprintf(stderr,
                    "error: %s must be between %d and 1000\n",
                    action.c_str(), minimum);
                return 2;
            }
            if (action == "fill-fps")
                state.fillFps = static_cast<int>(parsed);
            else
                state.targetFps = static_cast<unsigned>(parsed);
        } else if (action == "max-presented-fps") {
            if (rest.size() != 2) {
                usage();
                return 2;
            }
            char* end{};
            const long parsed = std::strtol(rest[1].c_str(), &end, 10);
            if (!end || *end != '\0' ||
                !(parsed == -1 || parsed == 0 ||
                  (parsed >= 20 && parsed <= 1000))) {
                std::fprintf(stderr,
                    "error: max-presented-fps must be -1, 0 or 20..1000\n");
                return 2;
            }
            state.maxPresentedFps = static_cast<int>(parsed);
        } else {
            std::fprintf(stderr, "error: unknown control action '%s'\n",
                action.c_str());
            return 2;
        }

        if (!openfg::control::store(openfg::control::defaultPath(), state,
                &error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        const std::string text = openfg::control::serialize(state);
        std::printf("pid %u:\n%s", state.pid, text.c_str());
        return 0;
    }

}

int main(int argc, char** argv) {
    if (argc < 2) {
        usage();
        return 2;
    }

    std::vector<std::string> args(argv + 1, argv + argc);
    const std::string command = args.front();
    args.erase(args.begin());

    if (command == "--version" || command == "-V" || command == "version") {
        if (!args.empty()) {
            usage();
            return 2;
        }
        std::printf("openfg-cli %s\n", OPENFG_VERSION);
        return 0;
    }

    if (command == "path") {
        if (!args.empty()) {
            usage();
            return 2;
        }
        std::printf("%s\n", openfg::config::defaultPath().c_str());
        return 0;
    }

    if (command == "control")
        return controlCommand(args);

    if (command == "status")
        return statusCommand(args);

    if (command == "themes")
        return themesCommand(args);

    if (command == "plugins")
        return pluginsCommand(args);

    if (command == "ui")
        return uiCommand(args);

    if (command == "init") {
        bool force{false};
        for (const auto& arg : args) {
            if (arg == "--force")
                force = true;
            else {
                usage();
                return 2;
            }
        }
        return init(openfg::config::defaultPath(), force);
    }

    if (command == "test") {
        if (args.empty()) {
            usage();
            return 2;
        }
        return testNames(args);
    }

    if (command == "validate" || command == "show") {
        if (args.size() > 1) {
            usage();
            return 2;
        }
        const std::filesystem::path path = args.empty()
            ? openfg::config::defaultPath()
            : std::filesystem::path(args.front());
        return command == "validate" ? validate(path) : show(path);
    }

    if (command == "--help" || command == "-h" || command == "help") {
        usage();
        return 0;
    }

    usage();
    return 2;
}
