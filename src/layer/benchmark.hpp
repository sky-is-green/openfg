/* SPDX-License-Identifier: MIT */
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace openfg_layer {

struct BenchmarkMetadata {
    unsigned pid{};
    std::string process;
    std::string display;
    double displayRefresh{};
    unsigned width{};
    unsigned height{};
    std::string generator{"ffx"};
    bool performanceMode{};
    bool videoSafe{};
    bool crossGpu{};
    bool vrrCapable{};
    bool vrrEnabled{};
    unsigned multiplier{2};
    double fillFps{};
    unsigned targetFps{};
    int maxPresentedFps{};
};

struct BenchmarkSample {
    uint32_t generated{};
    double overheadMs{};
    double sourceMs{};
    double generateMs{};
    double copyMs{};
    double presentMs{};
    bool pathValid{};
    bool generating{};
    unsigned multiplier{2};
    double fillFps{};
};

struct BenchmarkStats {
    uint64_t samples{};
    uint64_t generated{};
    uint64_t presented{};
    double durationS{};
    double appFps{};
    double presentedFps{};
    double generatedPct{};

    double frameMinMs{};
    double frameMeanMs{};
    double frameP50Ms{};
    double frameP95Ms{};
    double frameP99Ms{};
    double frameP999Ms{};
    double frameMaxMs{};
    double outFrameP50Ms{};
    double outFrameP95Ms{};
    double outFrameP99Ms{};
    double jitterMs{};
    double low1Fps{};
    double low01Fps{};
    double generatedMean{};
    uint32_t generatedMin{};
    uint32_t generatedMax{};

    double overheadMeanMs{};
    double overheadP50Ms{};
    double overheadP95Ms{};
    double overheadP99Ms{};

    uint64_t presentLatencySamples{};
    double presentLatencyP50Ms{};
    double presentLatencyP95Ms{};
    double presentLatencyP99Ms{};

    uint64_t pathSamples{};
    double sourceMeanMs{};
    double generateMeanMs{};
    double generateP50Ms{};
    double generateP95Ms{};
    double copyMeanMs{};
    double presentMeanMs{};
};

struct BenchmarkLive {
    bool active{};
    uint64_t sessionSamples{};
    uint64_t sessionGenerated{};
    double sessionElapsedS{};
    std::string csvPath;
    std::string jsonPath;
    BenchmarkStats rolling;
};

/// Streams per-frame benchmark samples to CSV and writes a JSON summary.
///
/// Recording is intentionally independent of the debug log and of the
/// generator: even idle/paused frames are sampled, so A/B comparisons can
/// include baseline and generated segments. It runs on the layer's present
/// thread, so sampling is O(1) and only the final JSON report sorts samples.
class BenchmarkRecorder {
public:
    BenchmarkRecorder() = default;
    ~BenchmarkRecorder();
    BenchmarkRecorder(const BenchmarkRecorder&) = delete;
    BenchmarkRecorder& operator=(const BenchmarkRecorder&) = delete;

    /// Start a recording. `requestedPath` may be empty (auto path under the
    /// state directory), a path prefix, or a path ending in `.csv`/`.json`.
    bool start(const BenchmarkMetadata& metadata,
        const std::string& requestedPath, std::string* error = nullptr);

    /// Record one real application frame. The first call only establishes the
    /// time base; subsequent calls compute the interval from the previous one.
    void record(std::chrono::steady_clock::time_point now,
        const BenchmarkSample& sample);

    /// Record a completed present-latency sample (present_timing enabled).
    void observePresentLatency(double ms);

    /// Write a partial JSON checkpoint and flush the CSV when due.
    bool maybeCheckpoint(std::chrono::steady_clock::time_point now,
        double intervalSeconds = 5.0);

    /// Flush CSV and write the complete JSON summary. Idempotent.
    bool finish(std::chrono::steady_clock::time_point now);

    [[nodiscard]] bool active() const { return m_active; }
    [[nodiscard]] BenchmarkLive live(
        std::chrono::steady_clock::time_point now) const;
    [[nodiscard]] const std::string& csvPath() const { return m_csvPath; }
    [[nodiscard]] const std::string& jsonPath() const { return m_jsonPath; }
    [[nodiscard]] double lastPresentLatencyMs() const {
        return m_lastLatencyMs;
    }

    /// Resolve a user path/prefix into CSV and JSON file paths.
    static std::pair<std::string, std::string> resolvePaths(
        const std::string& requestedPath);

private:
    struct Record {
        std::string mode;
        double elapsedMs{};
        double frameMs{};
        double outFrameMs{};
        double overheadMs{};
        double sourceMs{};
        double generateMs{};
        double copyMs{};
        double presentMs{};
        uint32_t generated{};
        bool pathValid{};
        bool generating{};
        unsigned multiplier{2};
        double fillFps{};
    };

    BenchmarkStats computeStats(const std::vector<const Record*>& records,
        const std::vector<double>* latencies = nullptr) const;
    bool writeJson(bool complete, std::chrono::steady_clock::time_point now);
    void closeCsv();

    BenchmarkMetadata m_metadata;
    std::string m_csvPath;
    std::string m_jsonPath;
    std::FILE* m_csv{};
    bool m_active{};
    long long m_startedEpochMs{};
    std::chrono::steady_clock::time_point m_startedSteady{};
    std::chrono::steady_clock::time_point m_lastSteady{};
    std::chrono::steady_clock::time_point m_lastCheckpoint{};
    std::vector<Record> m_records;
    std::deque<Record> m_recent;
    std::vector<double> m_latencies;
    uint64_t m_totalGenerated{};
    double m_lastLatencyMs{-1.0};
};

} // namespace openfg_layer
