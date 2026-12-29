/* SPDX-License-Identifier: MIT */

#include "benchmark.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <system_error>
#include <unistd.h>

namespace openfg_layer {
namespace {

    constexpr size_t kRecentSamples = 600;

    std::filesystem::path stateDir() {
        if (const char* state = std::getenv("XDG_STATE_HOME"); state && *state)
            return std::filesystem::path(state) / "openfg";
        if (const char* home = std::getenv("HOME"); home && *home)
            return std::filesystem::path(home) / ".local" / "state" / "openfg";
        return "/tmp/openfg";
    }

    long long epochMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }

    double percentile(const std::vector<double>& sorted, double fraction) {
        if (sorted.empty())
            return 0.0;
        const size_t index = std::min(sorted.size() - 1,
            static_cast<size_t>(fraction *
                static_cast<double>(sorted.size() - 1)));
        return sorted[index];
    }

    double mean(const std::vector<double>& values) {
        if (values.empty())
            return 0.0;
        double total = 0.0;
        for (const double value : values)
            total += value;
        return total / static_cast<double>(values.size());
    }

    std::vector<double> sortedCopy(std::vector<double> values) {
        std::sort(values.begin(), values.end());
        return values;
    }

    double lowFps(const std::vector<double>& sortedMs, double fraction) {
        if (sortedMs.empty())
            return 0.0;
        size_t count = static_cast<size_t>(
            std::ceil(fraction * static_cast<double>(sortedMs.size())));
        count = std::clamp<size_t>(count, 1, sortedMs.size());
        double total = 0.0;
        for (size_t i = sortedMs.size() - count; i < sortedMs.size(); i++)
            total += sortedMs[i];
        if (!(total > 0.0))
            return 0.0;
        return static_cast<double>(count) * 1000.0 / total;
    }

    std::string modeLabel(bool generating, unsigned multiplier,
                          double fillFps) {
        if (!generating)
            return "idle";
        std::string result = "generating " + std::to_string(multiplier) + "x";
        if (fillFps > 0.5) {
            result += " fill " + std::to_string(
                static_cast<unsigned long>(std::llround(fillFps)));
        } else if (fillFps < -0.5) {
            result += " fill auto";
        }
        return result;
    }

    std::string escapeJson(const std::string& value) {
        std::string result;
        result.reserve(value.size() + 8);
        for (const unsigned char c : value) {
            switch (c) {
                case '"': result += "\\\""; break;
                case '\\': result += "\\\\"; break;
                case '\n': result += "\\n"; break;
                case '\r': result += "\\r"; break;
                case '\t': result += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char buffer[8]{};
                        std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                            static_cast<unsigned>(c));
                        result += buffer;
                    } else {
                        result.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
        return result;
    }

    std::string lowerExtension(const std::filesystem::path& path) {
        std::string extension = path.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
        return extension;
    }

    void writeStats(std::ostream& out, const BenchmarkStats& stats) {
        out << std::fixed << std::setprecision(3)
            << "{\n"
            << "      \"samples\": " << stats.samples << ",\n"
            << "      \"generated\": " << stats.generated << ",\n"
            << "      \"presented\": " << stats.presented << ",\n"
            << "      \"duration_s\": " << stats.durationS << ",\n"
            << "      \"app_fps\": " << stats.appFps << ",\n"
            << "      \"presented_fps\": " << stats.presentedFps << ",\n"
            << "      \"generated_pct\": " << stats.generatedPct << ",\n"
            << "      \"frame_ms\": {\n"
            << "        \"min\": " << stats.frameMinMs << ",\n"
            << "        \"mean\": " << stats.frameMeanMs << ",\n"
            << "        \"p50\": " << stats.frameP50Ms << ",\n"
            << "        \"p95\": " << stats.frameP95Ms << ",\n"
            << "        \"p99\": " << stats.frameP99Ms << ",\n"
            << "        \"p999\": " << stats.frameP999Ms << ",\n"
            << "        \"max\": " << stats.frameMaxMs << "\n"
            << "      },\n"
            << "      \"out_frame_ms\": {\n"
            << "        \"p50\": " << stats.outFrameP50Ms << ",\n"
            << "        \"p95\": " << stats.outFrameP95Ms << ",\n"
            << "        \"p99\": " << stats.outFrameP99Ms << "\n"
            << "      },\n"
            << "      \"jitter_ms\": " << stats.jitterMs << ",\n"
            << "      \"low_1pct_fps\": " << stats.low1Fps << ",\n"
            << "      \"low_0p1pct_fps\": " << stats.low01Fps << ",\n"
            << "      \"generated_per_frame\": {\n"
            << "        \"mean\": " << stats.generatedMean << ",\n"
            << "        \"min\": " << stats.generatedMin << ",\n"
            << "        \"max\": " << stats.generatedMax << "\n"
            << "      },\n"
            << "      \"overhead_ms\": {\n"
            << "        \"mean\": " << stats.overheadMeanMs << ",\n"
            << "        \"p50\": " << stats.overheadP50Ms << ",\n"
            << "        \"p95\": " << stats.overheadP95Ms << ",\n"
            << "        \"p99\": " << stats.overheadP99Ms << "\n"
            << "      },\n"
            << "      \"present_latency_ms\": {\n"
            << "        \"samples\": " << stats.presentLatencySamples << ",\n"
            << "        \"p50\": " << stats.presentLatencyP50Ms << ",\n"
            << "        \"p95\": " << stats.presentLatencyP95Ms << ",\n"
            << "        \"p99\": " << stats.presentLatencyP99Ms << "\n"
            << "      },\n"
            << "      \"path_ms\": {\n"
            << "        \"samples\": " << stats.pathSamples << ",\n"
            << "        \"source_mean\": " << stats.sourceMeanMs << ",\n"
            << "        \"generate_mean\": " << stats.generateMeanMs << ",\n"
            << "        \"generate_p50\": " << stats.generateP50Ms << ",\n"
            << "        \"generate_p95\": " << stats.generateP95Ms << ",\n"
            << "        \"copy_mean\": " << stats.copyMeanMs << ",\n"
            << "        \"present_mean\": " << stats.presentMeanMs << "\n"
            << "      }\n"
            << "    }";
    }

}

std::pair<std::string, std::string> BenchmarkRecorder::resolvePaths(
    const std::string& requestedPath) {
    if (requestedPath.empty()) {
        const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const auto base = stateDir() / "benchmark" /
            ("benchmark-" + std::to_string(static_cast<long long>(::getpid())) +
             "-" + std::to_string(stamp));
        return {base.string() + ".csv", base.string() + ".json"};
    }

    const std::filesystem::path path(requestedPath);
    const std::string extension = lowerExtension(path);
    if (extension == ".json") {
        auto csv = path;
        csv.replace_extension(".csv");
        return {csv.string(), path.string()};
    }
    if (extension == ".csv") {
        auto json = path;
        json.replace_extension(".json");
        return {path.string(), json.string()};
    }
    return {path.string() + ".csv", path.string() + ".json"};
}

BenchmarkRecorder::~BenchmarkRecorder() {
    if (m_active)
        finish(std::chrono::steady_clock::now());
    else
        closeCsv();
}

bool BenchmarkRecorder::start(const BenchmarkMetadata& metadata,
    const std::string& requestedPath, std::string* error) {
    if (m_active) {
        if (error)
            *error = "benchmark already active";
        return false;
    }

    const auto [csvPath, jsonPath] = resolvePaths(requestedPath);
    std::error_code ec;
    const std::filesystem::path csvFile(csvPath);
    if (csvFile.has_parent_path())
        std::filesystem::create_directories(csvFile.parent_path(), ec);
    if (ec) {
        if (error)
            *error = "cannot create benchmark directory: " + ec.message();
        return false;
    }

    std::FILE* csv = std::fopen(csvPath.c_str(), "w");
    if (!csv) {
        if (error)
            *error = "cannot write " + csvPath + ": " + std::strerror(errno);
        return false;
    }
    std::fputs(
        "elapsed_ms,app_frame_ms,out_frame_ms,generated,overhead_ms,"
        "source_ms,generate_ms,copy_ms,present_ms,last_present_latency_ms,"
        "generating,multiplier,fill_fps,mode\n", csv);
    std::fflush(csv);

    m_metadata = metadata;
    m_csvPath = csvPath;
    m_jsonPath = jsonPath;
    m_csv = csv;
    m_active = true;
    m_startedEpochMs = epochMs();
    m_startedSteady = {};
    m_lastSteady = {};
    m_lastCheckpoint = {};
    m_records.clear();
    m_recent.clear();
    m_latencies.clear();
    m_totalGenerated = 0;
    m_lastLatencyMs = -1.0;
    return true;
}

void BenchmarkRecorder::record(std::chrono::steady_clock::time_point now,
    const BenchmarkSample& sample) {
    if (!m_active)
        return;
    if (m_lastSteady == std::chrono::steady_clock::time_point{}) {
        m_startedSteady = now;
        m_lastSteady = now;
        m_lastCheckpoint = now;
        return;
    }

    const double frameMs =
        std::chrono::duration<double, std::milli>(now - m_lastSteady).count();
    if (!(frameMs > 0.0))
        return;
    const double elapsedMs =
        std::chrono::duration<double, std::milli>(now - m_startedSteady).count();
    const double outFrameMs =
        frameMs / static_cast<double>(1u + sample.generated);
    const double overheadMs = std::max(0.0, sample.overheadMs);

    Record record;
    record.mode = modeLabel(sample.generating, sample.multiplier,
        sample.fillFps);
    record.elapsedMs = elapsedMs;
    record.frameMs = frameMs;
    record.outFrameMs = outFrameMs;
    record.overheadMs = overheadMs;
    record.sourceMs = std::max(0.0, sample.sourceMs);
    record.generateMs = std::max(0.0, sample.generateMs);
    record.copyMs = std::max(0.0, sample.copyMs);
    record.presentMs = std::max(0.0, sample.presentMs);
    record.generated = sample.generated;
    record.pathValid = sample.pathValid;
    record.generating = sample.generating;
    record.multiplier = sample.multiplier;
    record.fillFps = sample.fillFps;
    m_records.push_back(record);
    m_recent.push_back(record);
    while (m_recent.size() > kRecentSamples)
        m_recent.pop_front();
    m_totalGenerated += sample.generated;

    if (m_csv) {
        std::fprintf(m_csv, "%.3f,%.3f,%.3f,%u,%.3f,",
            elapsedMs, frameMs, outFrameMs, sample.generated, overheadMs);
        if (sample.pathValid) {
            std::fprintf(m_csv, "%.3f,%.3f,%.3f,%.3f,",
                record.sourceMs, record.generateMs, record.copyMs,
                record.presentMs);
        } else {
            std::fputs(",,,,", m_csv);
        }
        if (m_lastLatencyMs >= 0.0)
            std::fprintf(m_csv, "%.3f,", m_lastLatencyMs);
        else
            std::fputs(",", m_csv);
        std::fprintf(m_csv, "%d,%u,%.0f,%s\n",
            sample.generating ? 1 : 0, sample.multiplier,
            sample.fillFps, record.mode.c_str());
    }

    m_lastSteady = now;
}

void BenchmarkRecorder::observePresentLatency(double ms) {
    if (!(ms > 0.0))
        return;
    m_lastLatencyMs = ms;
    if (m_active)
        m_latencies.push_back(ms);
}

BenchmarkStats BenchmarkRecorder::computeStats(
    const std::vector<const Record*>& records,
    const std::vector<double>* latencies) const {
    BenchmarkStats stats;
    if (records.empty())
        return stats;

    std::vector<double> frames;
    std::vector<double> outFrames;
    std::vector<double> overheads;
    std::vector<double> sources;
    std::vector<double> generates;
    std::vector<double> copies;
    std::vector<double> presents;
    std::vector<uint32_t> generatedCounts;
    frames.reserve(records.size());
    outFrames.reserve(records.size());
    overheads.reserve(records.size());
    sources.reserve(records.size());
    generates.reserve(records.size());
    copies.reserve(records.size());
    presents.reserve(records.size());
    generatedCounts.reserve(records.size());

    double totalFrameMs = 0.0;
    double totalGenerated = 0.0;
    for (const Record* record : records) {
        frames.push_back(record->frameMs);
        outFrames.push_back(record->outFrameMs);
        overheads.push_back(record->overheadMs);
        generatedCounts.push_back(record->generated);
        totalFrameMs += record->frameMs;
        totalGenerated += static_cast<double>(record->generated);
        if (record->pathValid) {
            sources.push_back(record->sourceMs);
            generates.push_back(record->generateMs);
            copies.push_back(record->copyMs);
            presents.push_back(record->presentMs);
        }
    }

    const double durationS = totalFrameMs / 1000.0;
    const double samples = static_cast<double>(records.size());
    stats.samples = records.size();
    stats.generated = static_cast<uint64_t>(std::llround(totalGenerated));
    stats.presented = stats.samples + stats.generated;
    stats.durationS = durationS;
    stats.appFps = durationS > 0.0 ? samples / durationS : 0.0;
    stats.presentedFps = durationS > 0.0
        ? static_cast<double>(stats.presented) / durationS : 0.0;
    stats.generatedPct = stats.presented > 0
        ? 100.0 * static_cast<double>(stats.generated) /
            static_cast<double>(stats.presented) : 0.0;

    const std::vector<double> sortedFrames = sortedCopy(frames);
    const std::vector<double> sortedOut = sortedCopy(outFrames);
    const std::vector<double> sortedOverhead = sortedCopy(overheads);
    stats.frameMinMs = sortedFrames.front();
    stats.frameMaxMs = sortedFrames.back();
    stats.frameMeanMs = mean(frames);
    stats.frameP50Ms = percentile(sortedFrames, 0.50);
    stats.frameP95Ms = percentile(sortedFrames, 0.95);
    stats.frameP99Ms = percentile(sortedFrames, 0.99);
    stats.frameP999Ms = percentile(sortedFrames, 0.999);
    stats.outFrameP50Ms = percentile(sortedOut, 0.50);
    stats.outFrameP95Ms = percentile(sortedOut, 0.95);
    stats.outFrameP99Ms = percentile(sortedOut, 0.99);
    stats.low1Fps = lowFps(sortedFrames, 0.01);
    stats.low01Fps = lowFps(sortedFrames, 0.001);

    double jitterTotal = 0.0;
    for (size_t i = 1; i < frames.size(); i++)
        jitterTotal += std::abs(frames[i] - frames[i - 1]);
    stats.jitterMs = frames.size() > 1
        ? jitterTotal / static_cast<double>(frames.size() - 1) : 0.0;

    stats.generatedMin = *std::min_element(
        generatedCounts.begin(), generatedCounts.end());
    stats.generatedMax = *std::max_element(
        generatedCounts.begin(), generatedCounts.end());
    stats.generatedMean = totalGenerated / samples;

    stats.overheadMeanMs = mean(overheads);
    stats.overheadP50Ms = percentile(sortedOverhead, 0.50);
    stats.overheadP95Ms = percentile(sortedOverhead, 0.95);
    stats.overheadP99Ms = percentile(sortedOverhead, 0.99);

    if (latencies && !latencies->empty()) {
        const std::vector<double> sortedLatency = sortedCopy(*latencies);
        stats.presentLatencySamples = latencies->size();
        stats.presentLatencyP50Ms = percentile(sortedLatency, 0.50);
        stats.presentLatencyP95Ms = percentile(sortedLatency, 0.95);
        stats.presentLatencyP99Ms = percentile(sortedLatency, 0.99);
    }

    if (!generates.empty()) {
        const std::vector<double> sortedGenerate = sortedCopy(generates);
        stats.pathSamples = generates.size();
        stats.sourceMeanMs = mean(sources);
        stats.generateMeanMs = mean(generates);
        stats.generateP50Ms = percentile(sortedGenerate, 0.50);
        stats.generateP95Ms = percentile(sortedGenerate, 0.95);
        stats.copyMeanMs = mean(copies);
        stats.presentMeanMs = mean(presents);
    }
    return stats;
}

BenchmarkLive BenchmarkRecorder::live(
    std::chrono::steady_clock::time_point now) const {
    (void)now;
    BenchmarkLive result;
    result.active = m_active;
    result.csvPath = m_csvPath;
    result.jsonPath = m_jsonPath;
    if (m_startedSteady != std::chrono::steady_clock::time_point{} &&
        m_lastSteady != std::chrono::steady_clock::time_point{}) {
        result.sessionElapsedS =
            std::chrono::duration<double>(m_lastSteady -
                m_startedSteady).count();
    }
    result.sessionSamples = m_records.size();
    result.sessionGenerated = m_totalGenerated;
    std::vector<const Record*> recent;
    recent.reserve(m_recent.size());
    for (const Record& record : m_recent)
        recent.push_back(&record);
    result.rolling = computeStats(recent, nullptr);
    return result;
}

bool BenchmarkRecorder::writeJson(bool complete,
    std::chrono::steady_clock::time_point now) {
    (void)now;
    std::error_code ec;
    const std::filesystem::path target(m_jsonPath);
    if (target.has_parent_path())
        std::filesystem::create_directories(target.parent_path(), ec);
    const auto temporary = std::filesystem::path(
        m_jsonPath + ".tmp." + std::to_string(static_cast<long long>(::getpid())));
    std::ofstream out(temporary, std::ios::trunc);
    if (!out.is_open())
        return false;

    std::vector<const Record*> all;
    all.reserve(m_records.size());
    for (const Record& record : m_records)
        all.push_back(&record);

    const BenchmarkStats overall = complete
        ? computeStats(all, &m_latencies)
        : computeStats([&] {
            std::vector<const Record*> recent;
            recent.reserve(m_recent.size());
            for (const Record& record : m_recent)
                recent.push_back(&record);
            return recent;
        }(), nullptr);

    uint64_t generated{};
    for (const Record* record : all)
        generated += record->generated;
    const auto endedEpochMs = epochMs();

    out << "{\n"
        << "  \"version\": 1,\n"
        << "  \"complete\": " << (complete ? "true" : "false") << ",\n"
        << "  \"started_ms\": " << m_startedEpochMs << ",\n"
        << "  \"ended_ms\": " << endedEpochMs << ",\n"
        << "  \"csv\": \"" << escapeJson(m_csvPath) << "\",\n"
        << "  \"pid\": " << m_metadata.pid << ",\n"
        << "  \"process\": \"" << escapeJson(m_metadata.process) << "\",\n"
        << "  \"display\": \"" << escapeJson(m_metadata.display) << "\",\n"
        << "  \"display_refresh_hz\": " << m_metadata.displayRefresh << ",\n"
        << "  \"width\": " << m_metadata.width << ",\n"
        << "  \"height\": " << m_metadata.height << ",\n"
        << "  \"generator\": \"" << escapeJson(m_metadata.generator) << "\",\n"
        << "  \"performance_mode\": "
        << (m_metadata.performanceMode ? "true" : "false") << ",\n"
        << "  \"video_safe\": " << (m_metadata.videoSafe ? "true" : "false") << ",\n"
        << "  \"cross_gpu\": " << (m_metadata.crossGpu ? "true" : "false") << ",\n"
        << "  \"vrr_capable\": " << (m_metadata.vrrCapable ? "true" : "false")
        << ",\n"
        << "  \"vrr_enabled\": " << (m_metadata.vrrEnabled ? "true" : "false")
        << ",\n"
        << "  \"multiplier\": " << m_metadata.multiplier << ",\n"
        << "  \"fill_fps\": " << m_metadata.fillFps << ",\n"
        << "  \"target_fps\": " << m_metadata.targetFps << ",\n"
        << "  \"max_presented_fps\": " << m_metadata.maxPresentedFps << ",\n"
        << "  \"frames\": {\n"
        << "    \"samples\": " << all.size() << ",\n"
        << "    \"generated\": " << generated << ",\n"
        << "    \"presented\": " << all.size() + generated << "\n"
        << "  },\n";

    if (complete) {
        out << "  \"overall\": ";
        writeStats(out, overall);
        out << ",\n  \"modes\": {\n";

        std::map<std::string, std::vector<const Record*>> groups;
        for (const Record& record : m_records)
            groups[record.mode].push_back(&record);
        bool first = true;
        for (const auto& [name, records] : groups) {
            if (!first)
                out << ",\n";
            first = false;
            out << "    \"" << escapeJson(name) << "\": ";
            writeStats(out, computeStats(records, nullptr));
        }
        out << "\n  }\n";
    } else {
        out << "  \"checkpoint\": true,\n"
            << "  \"rolling\": ";
        writeStats(out, overall);
        out << "\n";
    }
    out << "}\n";
    out.close();
    if (!out) {
        std::filesystem::remove(temporary, ec);
        return false;
    }
    std::filesystem::rename(temporary, target, ec);
    if (ec) {
        std::filesystem::remove(temporary, ec);
        return false;
    }
    return true;
}

bool BenchmarkRecorder::maybeCheckpoint(
    std::chrono::steady_clock::time_point now, double intervalSeconds) {
    if (!m_active)
        return false;
    if (m_lastSteady == std::chrono::steady_clock::time_point{})
        return false;
    if (m_lastCheckpoint == std::chrono::steady_clock::time_point{}) {
        m_lastCheckpoint = m_lastSteady;
        return false;
    }
    const double elapsed =
        std::chrono::duration<double>(now - m_lastCheckpoint).count();
    if (elapsed < intervalSeconds)
        return false;
    m_lastCheckpoint = now;
    if (m_csv)
        std::fflush(m_csv);
    return writeJson(false, now);
}

bool BenchmarkRecorder::finish(std::chrono::steady_clock::time_point now) {
    if (!m_active)
        return false;
    const bool written = writeJson(true, now);
    if (m_csv)
        std::fflush(m_csv);
    closeCsv();
    m_active = false;
    return written;
}

void BenchmarkRecorder::closeCsv() {
    if (m_csv) {
        std::fclose(m_csv);
        m_csv = nullptr;
    }
}

} // namespace openfg_layer
