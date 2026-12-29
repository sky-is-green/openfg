/* SPDX-License-Identifier: MIT */

#include "layer/status.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

int main() {
    const auto directory = std::filesystem::temp_directory_path() /
        ("openfg-status-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(directory);
    setenv("XDG_STATE_HOME", directory.c_str(), 1);
    openfg_layer::Status status;
    status.state = "generating";
    status.multiplier = 2;
    status.appFps = 30.0;
    status.presentedFps = 60.0;
    status.overheadMs = 0.75;
    status.overlay = true;
    status.paused = false;
    status.fillFps = -1.0;
    status.targetFps = 82;
    status.maxPresentedFps = -1;
    status.generator = "ffx";
    status.performanceMode = true;
    status.vrrCapable = true;
    status.vrrEnabled = true;
    status.benchmark = true;
    status.benchmarkCsv = "/tmp/bench.csv";
    status.benchmarkJson = "/tmp/bench.json";
    status.benchmarkSamples = 120;
    status.benchmarkAppFps = 30.0;
    status.benchmarkPresentedFps = 60.0;
    status.benchmarkP50Ms = 33.3;
    status.benchmarkP95Ms = 34.5;
    status.benchmarkP99Ms = 35.0;
    status.benchmarkLow1Fps = 28.0;
    status.benchmarkLow01Fps = 25.0;
    status.benchmarkJitterMs = 0.5;
    status.benchmarkOverheadMs = 0.8;
    status.benchmarkOverheadP95Ms = 1.2;
    openfg_layer::writeStatus(status);
    const auto path = directory / "openfg" / "status.json";
    std::ifstream input{path};
    std::string text((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
    const bool ok = std::filesystem::is_regular_file(path) &&
        text.find("\"state\": \"generating\"") != std::string::npos &&
        text.find("\"app_fps\": 30") != std::string::npos &&
        text.find("\"multiplier\": 2") != std::string::npos &&
        text.find("\"overlay\": true") != std::string::npos &&
        text.find("\"paused\": false") != std::string::npos &&
        text.find("\"fill_fps\": -1") != std::string::npos &&
        text.find("\"target_fps\": 82") != std::string::npos &&
        text.find("\"max_presented_fps\": -1") != std::string::npos &&
        text.find("\"performance_mode\": true") != std::string::npos &&
        text.find("\"vrr_capable\": true") != std::string::npos &&
        text.find("\"vrr_enabled\": true") != std::string::npos &&
        text.find("\"benchmark\": true") != std::string::npos &&
        text.find("\"benchmark_csv\": \"/tmp/bench.csv\"") != std::string::npos &&
        text.find("\"benchmark_p95_ms\": 34.5") != std::string::npos &&
        text.find("\"benchmark_low01_fps\": 25") != std::string::npos;
    std::filesystem::remove_all(directory);
    if (!ok) {
        std::fprintf(stderr, "status checks failed\n");
        return 1;
    }
    std::printf("status checks passed\n");
    return 0;
}
