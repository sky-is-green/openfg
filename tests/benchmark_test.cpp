/* SPDX-License-Identifier: MIT */

#include "layer/benchmark.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

namespace {

    int failures{0};

    void expect(bool condition, const char* message) {
        if (condition)
            return;
        std::fprintf(stderr, "FAIL: %s\n", message);
        failures++;
    }

    std::string readFile(const std::filesystem::path& path) {
        std::ifstream input(path);
        std::ostringstream contents;
        contents << input.rdbuf();
        return contents.str();
    }

    bool containsNumber(const std::string& text, const std::string& key,
                        double expected, double tolerance = 0.01) {
        const std::string needle = "\"" + key + "\": ";
        const size_t pos = text.find(needle);
        if (pos == std::string::npos)
            return false;
        const size_t start = pos + needle.size();
        const size_t end = text.find_first_of(",\n}", start);
        if (end == std::string::npos)
            return false;
        try {
            const double actual = std::stod(text.substr(start, end - start));
            return std::abs(actual - expected) <= tolerance;
        } catch (...) {
            return false;
        }
    }

}

int main() {
    using namespace openfg_layer;
    using Clock = std::chrono::steady_clock;

    const auto directory = std::filesystem::temp_directory_path() /
        ("openfg-benchmark-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    setenv("XDG_STATE_HOME", directory.c_str(), 1);

    const auto [csvPath, jsonPath] = BenchmarkRecorder::resolvePaths(
        (directory / "run").string());
    expect(csvPath == (directory / "run.csv").string(),
        "prefix resolves to csv path");
    expect(jsonPath == (directory / "run.json").string(),
        "prefix resolves to json path");
    const auto [csvFromJson, jsonFromCsv] = BenchmarkRecorder::resolvePaths(
        (directory / "name.json").string());
    expect(csvFromJson == (directory / "name.csv").string() &&
        jsonFromCsv == (directory / "name.json").string(),
        "suffix resolves to matching pair");
    const auto [autoCsv, autoJson] = BenchmarkRecorder::resolvePaths("");
    expect(autoCsv.find("openfg/benchmark/benchmark-") != std::string::npos &&
        autoCsv.ends_with(".csv") && autoJson.ends_with(".json"),
        "empty path resolves under the state directory");

    BenchmarkRecorder recorder;
    BenchmarkMetadata metadata;
    metadata.pid = 123;
    metadata.process = "game\"x.exe";
    metadata.display = "DP-1";
    metadata.displayRefresh = 165.0;
    metadata.width = 2560;
    metadata.height = 1440;
    metadata.generator = "ffx";
    metadata.vrrCapable = true;
    metadata.vrrEnabled = false;
    metadata.multiplier = 2;
    metadata.fillFps = 0;
    metadata.targetFps = 60;
    metadata.maxPresentedFps = 165;

    std::string error;
    expect(recorder.start(metadata, (directory / "run").string(), &error),
        "recorder starts");
    expect(error.empty(), "start returns no error");

    const auto t0 = Clock::time_point{} + std::chrono::seconds(1);
    auto sample = BenchmarkSample{};
    sample.generating = true;
    sample.multiplier = 2;
    sample.fillFps = 0.0;
    sample.overheadMs = 0.7;

    recorder.record(t0, sample); // establishes the time base only

    auto now = t0;
    for (int i = 0; i < 1000; i++) {
        now += std::chrono::milliseconds(i == 500 ? 100 : 10);
        BenchmarkSample current = sample;
        current.generated = (i % 2 == 0) ? 1u : 0u;
        current.overheadMs = 0.5 + static_cast<double>(i % 5) * 0.1;
        current.generating = i < 500;
        current.fillFps = i < 10 ? -1.0 : 0.0;
        current.pathValid = (i % 3 != 0);
        current.sourceMs = 0.1;
        current.generateMs = 0.2;
        current.copyMs = 0.3;
        current.presentMs = 0.4;
        current.multiplier = 2;
        if (i == 101)
            recorder.observePresentLatency(4.0);
        if (i == 102)
            recorder.observePresentLatency(6.0);
        if (i == 103)
            recorder.observePresentLatency(8.0);
        if (i == 104)
            recorder.observePresentLatency(10.0);
        recorder.record(now, current);
    }

    const auto live = recorder.live(now);
    expect(live.active, "recorder is active live");
    expect(live.sessionSamples == 1000, "live session sample count");
    expect(live.sessionGenerated == 500, "live session generated count");
    expect(std::abs(live.rolling.appFps - 600.0 / 6.09) < 0.01,
        "rolling app fps");
    expect(std::abs(live.rolling.presentedFps - 900.0 / 6.09) < 0.01,
        "rolling presented fps");
    expect(std::abs(live.rolling.frameP95Ms - 10.0) < 0.001,
        "rolling frame p95");

    expect(recorder.maybeCheckpoint(now, 5.0), "checkpoint is written when due");
    const std::string checkpoint = readFile(jsonPath);
    expect(checkpoint.find("\"complete\": false") != std::string::npos &&
        checkpoint.find("\"checkpoint\": true") != std::string::npos &&
        checkpoint.find("\"rolling\"") != std::string::npos,
        "checkpoint JSON is partial");
    const std::string csv = readFile(csvPath);
    const size_t lines = static_cast<size_t>(
        std::count(csv.begin(), csv.end(), '\n'));
    expect(lines == 1001, "CSV has header and 1000 sample rows");
    expect(csv.find("elapsed_ms,app_frame_ms,out_frame_ms,generated,"
        "overhead_ms,source_ms,generate_ms,copy_ms,present_ms,"
        "last_present_latency_ms,generating,multiplier,fill_fps,mode\n") == 0,
        "CSV header");
    const std::string header =
        "elapsed_ms,app_frame_ms,out_frame_ms,generated,overhead_ms,"
        "source_ms,generate_ms,copy_ms,present_ms,last_present_latency_ms,"
        "generating,multiplier,fill_fps,mode\n";
    expect(csv.find(header) == 0 &&
        csv.find(header, 1) == std::string::npos,
        "CSV has one header");
    expect(csv.find(",generating 2x\n") != std::string::npos &&
        csv.find(",generating 2x fill auto\n") != std::string::npos,
        "CSV records generating and fill-auto mode labels");
    expect(csv.find(",idle\n") != std::string::npos,
        "CSV records the idle mode label");

    expect(recorder.finish(now), "recorder finishes");
    expect(!recorder.active(), "recorder is inactive after finish");
    const std::string summary = readFile(jsonPath);
    expect(summary.find("\"complete\": true") != std::string::npos,
        "summary is complete");
    expect(summary.find("\"vrr_capable\": true") != std::string::npos &&
        summary.find("\"vrr_enabled\": false") != std::string::npos,
        "summary records VRR metadata");
    expect(summary.find("\"process\": \"game\\\"x.exe\"") != std::string::npos,
        "JSON escapes string fields");
    expect(containsNumber(summary, "samples", 1000, 0.0),
        "overall samples in summary");
    expect(containsNumber(summary, "low_1pct_fps", 10000.0 / 190.0, 0.01),
        "1% low fps in summary");
    expect(containsNumber(summary, "low_0p1pct_fps", 10.0, 0.01),
        "0.1% low fps in summary");
    expect(containsNumber(summary, "jitter_ms", 180.0 / 999.0, 0.01),
        "jitter in summary");
    expect(containsNumber(summary, "p95", 10.0, 0.01),
        "frame p95 in summary");
    expect(summary.find("\"present_latency_ms\"") != std::string::npos &&
        summary.find("\"samples\": 4") != std::string::npos,
        "present latency samples in summary");
    expect(summary.find("\"generating 2x\"") != std::string::npos &&
        summary.find("\"idle\"") != std::string::npos,
        "per-mode buckets in summary");

    std::filesystem::remove_all(directory);
    if (failures == 0)
        std::printf("benchmark checks passed\n");
    return failures == 0 ? 0 : 1;
}
