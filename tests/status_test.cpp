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
    status.fillFps = 165.0;
    status.targetFps = 82;
    status.maxPresentedFps = -1;
    status.generator = "ffx";
    status.performanceMode = true;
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
        text.find("\"fill_fps\": 165") != std::string::npos &&
        text.find("\"target_fps\": 82") != std::string::npos &&
        text.find("\"max_presented_fps\": -1") != std::string::npos &&
        text.find("\"performance_mode\": true") != std::string::npos;
    std::filesystem::remove_all(directory);
    if (!ok) {
        std::fprintf(stderr, "status checks failed\n");
        return 1;
    }
    std::printf("status checks passed\n");
    return 0;
}
