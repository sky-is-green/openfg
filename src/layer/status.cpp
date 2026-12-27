/* SPDX-License-Identifier: MIT */

#include "status.hpp"

#include "config/config.hpp"

#include <chrono>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace openfg_layer {
namespace {

    // Keep status in the state directory: XDG_RUNTIME_DIR is private inside
    // the Proton/Steam Linux Runtime container, so a runtime-dir file is not
    // visible to the host tray, OSD or CLI.
    std::filesystem::path statusPath() {
        if (const char* state = std::getenv("XDG_STATE_HOME"); state && *state)
            return std::filesystem::path(state) / "openfg" / "status.json";
        if (const char* home = std::getenv("HOME"); home && *home)
            return std::filesystem::path(home) / ".local" / "state" /
                "openfg" / "status.json";
        return "/tmp/openfg-status.json";
    }

    std::string escape(const std::string& value) {
        std::string result;
        result.reserve(value.size());
        for (const char c : value) {
            switch (c) {
                case '\\': result += "\\\\"; break;
                case '"': result += "\\\""; break;
                case '\n': result += "\\n"; break;
                case '\r': result += "\\r"; break;
                case '\t': result += "\\t"; break;
                default: result += c; break;
            }
        }
        return result;
    }

    std::string processName() {
        const auto names = openfg::config::processNames();
        for (const auto& name : names) {
            if (name.size() <= 4)
                continue;
            std::string lower = name;
            for (char& c : lower)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (!lower.ends_with(".exe"))
                continue;
            const size_t separator = name.find_last_of("/\\");
            return separator == std::string::npos
                ? name : name.substr(separator + 1);
        }
        return names.empty() ? "unknown" : names.front();
    }

} // namespace

void writeStatus(const Status& status) {
    const auto path = statusPath();
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error)
        return;

    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto temporary = path.string() + ".tmp." +
        std::to_string(static_cast<long long>(::getpid()));
    std::ofstream out{temporary, std::ios::trunc};
    if (!out)
        return;
    out << "{\n"
        << "  \"pid\": " << static_cast<long long>(::getpid()) << ",\n"
        << "  \"process\": \"" << escape(processName()) << "\",\n"
        << "  \"state\": \"" << escape(status.state) << "\",\n"
        << "  \"multiplier\": " << status.multiplier << ",\n"
        << "  \"app_fps\": " << status.appFps << ",\n"
        << "  \"presented_fps\": " << status.presentedFps << ",\n"
        << "  \"overhead_ms\": " << status.overheadMs << ",\n"
        << "  \"overlay\": " << (status.overlay ? "true" : "false") << ",\n"
        << "  \"paused\": " << (status.paused ? "true" : "false") << ",\n"
        << "  \"fill_fps\": "
        << static_cast<long long>(status.fillFps) << ",\n"
        << "  \"target_fps\": " << status.targetFps << ",\n"
        << "  \"max_presented_fps\": " << status.maxPresentedFps << ",\n"
        << "  \"generator\": \"" << escape(status.generator) << "\",\n"
        << "  \"performance_mode\": "
        << (status.performanceMode ? "true" : "false") << ",\n"
        << "  \"vrr_capable\": " << (status.vrrCapable ? "true" : "false")
        << ",\n"
        << "  \"vrr_enabled\": " << (status.vrrEnabled ? "true" : "false")
        << ",\n"
        << "  \"benchmark\": "
        << (status.benchmark ? "true" : "false") << ",\n"
        << "  \"benchmark_csv\": \""
        << escape(status.benchmarkCsv) << "\",\n"
        << "  \"benchmark_json\": \""
        << escape(status.benchmarkJson) << "\",\n"
        << "  \"benchmark_samples\": " << status.benchmarkSamples << ",\n"
        << "  \"benchmark_app_fps\": " << status.benchmarkAppFps << ",\n"
        << "  \"benchmark_presented_fps\": "
        << status.benchmarkPresentedFps << ",\n"
        << "  \"benchmark_p50_ms\": " << status.benchmarkP50Ms << ",\n"
        << "  \"benchmark_p95_ms\": " << status.benchmarkP95Ms << ",\n"
        << "  \"benchmark_p99_ms\": " << status.benchmarkP99Ms << ",\n"
        << "  \"benchmark_low1_fps\": " << status.benchmarkLow1Fps << ",\n"
        << "  \"benchmark_low01_fps\": " << status.benchmarkLow01Fps << ",\n"
        << "  \"benchmark_jitter_ms\": " << status.benchmarkJitterMs << ",\n"
        << "  \"benchmark_overhead_ms\": " << status.benchmarkOverheadMs << ",\n"
        << "  \"benchmark_overhead_p95_ms\": "
        << status.benchmarkOverheadP95Ms << ",\n"
        << "  \"updated\": " << now << "\n"
        << "}\n";
    out.close();
    if (!out)
        return;
    std::filesystem::rename(temporary, path, error);
    if (error)
        std::filesystem::remove(temporary, error);
}

void clearStatus() {
    const auto path = statusPath();
    std::ifstream input{path};
    if (!input)
        return;
    const std::string text((std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());
    input.close();
    const std::string pid = "\"pid\": " + std::to_string(
        static_cast<long long>(::getpid())) + ",";
    if (text.find(pid) == std::string::npos)
        return;
    std::error_code error;
    std::filesystem::remove(path, error);
}

} // namespace openfg_layer
