/* SPDX-License-Identifier: MIT */

#include "overlay.hpp"

#include "openfg_shaders.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace openfg_layer {

namespace {

    constexpr uint32_t kPixelWidth = 5;
    constexpr uint32_t kPixelHeight = 7;
    constexpr uint32_t kCompactWidth = 3;
    constexpr uint32_t kCompactHeight = 5;
    constexpr uint32_t kPadding = 2;

    struct PixelGlyph {
        char character;
        std::array<uint8_t, kPixelHeight> rows;
    };

    struct CompactGlyph {
        char character;
        std::array<uint8_t, kCompactHeight> rows;
    };

    constexpr PixelGlyph kPixelGlyphs[] = {
        {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
        {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
        {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
        {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
        {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
        {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
        {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
        {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
        {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
        {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
        {'+', {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}},
        {'=', {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00}},
        {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
        {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
        {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
        {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
        {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
        {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
        {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
        {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}},
        {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
        {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
        {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
        {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
        {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
        {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
        {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
        {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
        {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
        {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
        {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
        {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}},
        {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
        {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
        {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
        {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
        {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
        {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
        {'a', {0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F}},
        {'b', {0x10, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x1E}},
        {'c', {0x00, 0x00, 0x0E, 0x10, 0x10, 0x10, 0x0E}},
        {'d', {0x01, 0x01, 0x0D, 0x13, 0x11, 0x13, 0x0D}},
        {'e', {0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E}},
        {'f', {0x06, 0x09, 0x08, 0x1C, 0x08, 0x08, 0x08}},
        {'g', {0x00, 0x00, 0x0F, 0x11, 0x0F, 0x01, 0x0E}},
        {'h', {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11}},
        {'i', {0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E}},
        {'j', {0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0C}},
        {'k', {0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12}},
        {'l', {0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
        {'m', {0x00, 0x00, 0x1A, 0x15, 0x15, 0x15, 0x15}},
        {'n', {0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11}},
        {'o', {0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E}},
        {'p', {0x00, 0x00, 0x1E, 0x11, 0x1E, 0x10, 0x10}},
        {'q', {0x00, 0x00, 0x0F, 0x11, 0x0F, 0x01, 0x01}},
        {'r', {0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10}},
        {'s', {0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E}},
        {'t', {0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06}},
        {'u', {0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D}},
        {'v', {0x00, 0x00, 0x11, 0x11, 0x11, 0x0A, 0x04}},
        {'w', {0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0A}},
        {'x', {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11}},
        {'y', {0x00, 0x00, 0x11, 0x11, 0x0F, 0x01, 0x0E}},
        {'z', {0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F}},
        {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06}},
        {':', {0x00, 0x06, 0x06, 0x00, 0x06, 0x06, 0x00}},
        {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
        {'/', {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}},
        {'(', {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}},
        {')', {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}},
        {'%', {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03}},
        {'|', {0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    };

    constexpr CompactGlyph kCompactGlyphs[] = {
        {'A', {0x2, 0x5, 0x7, 0x5, 0x5}},
        {'B', {0x6, 0x5, 0x6, 0x5, 0x6}},
        {'C', {0x3, 0x4, 0x4, 0x4, 0x3}},
        {'D', {0x6, 0x5, 0x5, 0x5, 0x6}},
        {'E', {0x7, 0x4, 0x6, 0x4, 0x7}},
        {'F', {0x7, 0x4, 0x6, 0x4, 0x4}},
        {'G', {0x3, 0x4, 0x5, 0x5, 0x3}},
        {'H', {0x5, 0x5, 0x7, 0x5, 0x5}},
        {'I', {0x7, 0x2, 0x2, 0x2, 0x7}},
        {'J', {0x1, 0x1, 0x1, 0x5, 0x2}},
        {'K', {0x5, 0x5, 0x6, 0x5, 0x5}},
        {'L', {0x4, 0x4, 0x4, 0x4, 0x7}},
        {'M', {0x5, 0x7, 0x7, 0x5, 0x5}},
        {'N', {0x5, 0x7, 0x5, 0x5, 0x5}},
        {'O', {0x2, 0x5, 0x5, 0x5, 0x2}},
        {'P', {0x6, 0x5, 0x6, 0x4, 0x4}},
        {'Q', {0x2, 0x5, 0x5, 0x6, 0x3}},
        {'R', {0x6, 0x5, 0x6, 0x5, 0x5}},
        {'S', {0x3, 0x4, 0x2, 0x1, 0x6}},
        {'T', {0x7, 0x2, 0x2, 0x2, 0x2}},
        {'U', {0x5, 0x5, 0x5, 0x5, 0x7}},
        {'V', {0x5, 0x5, 0x5, 0x5, 0x2}},
        {'W', {0x5, 0x5, 0x7, 0x7, 0x5}},
        {'X', {0x5, 0x5, 0x2, 0x5, 0x5}},
        {'Y', {0x5, 0x5, 0x2, 0x2, 0x2}},
        {'Z', {0x7, 0x1, 0x2, 0x4, 0x7}},
        {'0', {0x7, 0x5, 0x5, 0x5, 0x7}},
        {'1', {0x2, 0x6, 0x2, 0x2, 0x7}},
        {'2', {0x7, 0x1, 0x7, 0x4, 0x7}},
        {'3', {0x7, 0x1, 0x3, 0x1, 0x7}},
        {'4', {0x5, 0x5, 0x7, 0x1, 0x1}},
        {'5', {0x7, 0x4, 0x7, 0x1, 0x7}},
        {'6', {0x7, 0x4, 0x7, 0x5, 0x7}},
        {'7', {0x7, 0x1, 0x2, 0x2, 0x2}},
        {'8', {0x7, 0x5, 0x7, 0x5, 0x7}},
        {'9', {0x7, 0x5, 0x7, 0x1, 0x7}},
        {'.', {0x0, 0x0, 0x0, 0x0, 0x2}},
        {':', {0x0, 0x2, 0x0, 0x2, 0x0}},
        {'+', {0x0, 0x2, 0x7, 0x2, 0x0}},
        {'-', {0x0, 0x0, 0x7, 0x0, 0x0}},
        {'=', {0x0, 0x7, 0x0, 0x7, 0x0}},
        {'/', {0x1, 0x1, 0x2, 0x4, 0x4}},
        {'(', {0x1, 0x2, 0x2, 0x2, 0x1}},
        {')', {0x4, 0x2, 0x2, 0x2, 0x4}},
        {'%', {0x5, 0x1, 0x2, 0x4, 0x5}},
        {'|', {0x2, 0x2, 0x2, 0x2, 0x2}},
    };

    std::string formatDouble(double value, const char* format) {
        char buffer[64]{};
        std::snprintf(buffer, sizeof(buffer), format, value);
        return buffer;
    }

    std::string overlayStatus(const OverlayInfo& info, int detail) {
        if (info.paused) {
            if (detail == 0)
                return "pause";
            if (detail == 2)
                return "paused / real frames only";
            return "paused";
        }
        if (info.generating) {
            if (detail == 0)
                return "run";
            if (detail == 2)
                return "generating";
            return "running";
        }
        if (detail == 2)
            return "idle above gate";
        return "idle";
    }

    bool useCompactFont(const std::string& font);
    uint32_t glyphHeight(const std::string& font);
    const PixelGlyph* findPixelGlyph(char character);
    const CompactGlyph* findCompactGlyph(char character);

    std::vector<std::string> buildOverlaySegments(
        const OverlayInfo& info,
        const openfg::config::OverlayOptions& options,
        uint32_t real,
        uint32_t generated,
        const OverlayTelemetry& telemetry
    ) {
        const int detail = options.detail == "compact" ? 0
            : options.detail == "detailed" ? 2 : 1;
        const uint32_t total = real + generated;
        std::vector<std::string> segments;
        auto addLine = [&](const std::string& line) {
            segments.push_back(line);
        };
        auto metric = [&](double value, const char* format,
                          const char* suffix, const std::string& label) {
            if (telemetry.samples == 0)
                return label.empty() ? std::string("--")
                    : label + " --";
            const std::string rendered = formatDouble(value, format) + suffix;
            return label.empty() ? rendered : label + " " + rendered;
        };
        for (const auto& item : options.items) {
            if (item == "fps") {
                if (detail == 0)
                    addLine("OpenFG " + std::to_string(total) + " fps");
                else if (detail == 1)
                    addLine(std::to_string(real) + " real + " +
                        std::to_string(generated) + " gen = " +
                        std::to_string(total));
                else
                    addLine("OpenFG  " + std::to_string(real) + " real + " +
                        std::to_string(generated) + " gen = " +
                        std::to_string(total) + " fps");
            } else if (item == "real_fps") {
                if (detail == 0)
                    addLine(std::to_string(real));
                else if (detail == 1)
                    addLine("real " + std::to_string(real) + " fps");
                else
                    addLine("real/app " + std::to_string(real) + " fps");
            } else if (item == "gen_fps") {
                if (detail == 0)
                    addLine(std::to_string(generated));
                else if (detail == 1)
                    addLine("gen " + std::to_string(generated) + " fps");
                else
                    addLine("generated " + std::to_string(generated) + " fps");
            } else if (item == "frametime") {
                const double ms = real > 0 ? 1000.0 / real : 0.0;
                if (detail == 0)
                    addLine(formatDouble(ms, "%.1f") + " ms");
                else if (detail == 1)
                    addLine("frame " + formatDouble(ms, "%.1f") + " ms");
                else
                    addLine("real frame " + formatDouble(ms, "%.1f") +
                        " ms (" + std::to_string(real) + " fps)");
            } else if (item == "p50") {
                addLine(metric(telemetry.p50Ms, "%.1f", " ms",
                    detail == 0 ? "" : detail == 1 ? "p50" : "frame p50"));
            } else if (item == "p95") {
                addLine(metric(telemetry.p95Ms, "%.1f", " ms",
                    detail == 0 ? "" : detail == 1 ? "p95" : "frame p95"));
            } else if (item == "p99") {
                addLine(metric(telemetry.p99Ms, "%.1f", " ms",
                    detail == 0 ? "" : detail == 1 ? "p99" : "frame p99"));
            } else if (item == "jitter") {
                addLine(metric(telemetry.jitterMs, "%.2f", " ms",
                    detail == 0 ? "" : detail == 1 ? "jitter" : "frame jitter"));
            } else if (item == "ratio") {
                const double effective = real > 0
                    ? static_cast<double>(total) / static_cast<double>(real)
                    : 0.0;
                const double generatedPct = total > 0
                    ? 100.0 * static_cast<double>(generated) /
                        static_cast<double>(total)
                    : 0.0;
                if (detail == 0) {
                    addLine(formatDouble(effective, "%.2f") + "x");
                } else if (detail == 1) {
                    addLine("ratio " + formatDouble(effective, "%.2f") + "x");
                } else {
                    addLine("effective " + formatDouble(effective, "%.2f") +
                        "x (" + formatDouble(generatedPct, "%.0f") +
                        "% generated)");
                }
            } else if (item == "low1") {
                addLine(metric(telemetry.low1Fps, "%.0f", " fps",
                    detail == 0 ? "1%" : "1% low"));
            } else if (item == "low01") {
                addLine(metric(telemetry.low01Fps, "%.0f", " fps",
                    detail == 0 ? "0.1%" : "0.1% low"));
            } else if (item == "mode") {
                if (detail == 0) {
                    addLine(std::to_string(info.multiplier) + "x");
                } else if (detail == 1) {
                    std::string line = std::to_string(info.multiplier) +
                        "x " + info.generator;
                    if (info.performanceMode)
                        line += " perf";
                    addLine(line);
                } else {
                    std::string line = std::to_string(info.multiplier) +
                        "x " + info.generator;
                    if (info.generator == "ffx" || info.generator == "flow")
                        line += info.performanceMode
                            ? " / performance" : " / quality";
                    line += " / " + info.pacing;
                    line += info.crossGpu ? " / cross-GPU" : " / same-GPU";
                    if (info.videoSafe)
                        line += " / video-safe";
                    if (info.vrrEnabled)
                        line += " / VRR active";
                    else if (info.vrrCapable)
                        line += " / VRR capable";
                    addLine(line);
                }
            } else if (item == "state") {
                addLine(overlayStatus(info, detail));
            } else if (item == "fill") {
                const std::string value = info.fillFps < 0
                    ? "auto" : info.fillFps > 0
                    ? std::to_string(info.fillFps) : "off";
                if (detail == 0)
                    addLine(value);
                else if (detail == 1)
                    addLine("fill " + value);
                else
                    addLine("fill target " + value +
                        (info.fillFps > 0 ? " fps"
                         : info.fillFps < 0 ? " (refresh)" : ""));
            } else if (item == "gate") {
                const bool off = info.targetFps == 0 &&
                    info.maxPresentedFps == 0 && info.fillFps == 0;
                const std::string below = info.targetFps > 0
                    ? std::to_string(info.targetFps) : "auto";
                const std::string cap = info.maxPresentedFps < 0 ? "auto"
                    : info.maxPresentedFps == 0 ? "off"
                    : std::to_string(info.maxPresentedFps);
                if (off) {
                    if (detail == 0)
                        addLine("off");
                    else if (detail == 1)
                        addLine("gate off");
                    else
                        addLine("activation gate off");
                } else if (detail == 0) {
                    addLine("below " + below + " / cap " + cap);
                } else if (detail == 1) {
                    addLine("gate below " + below + " / cap " + cap);
                } else {
                    addLine("start below " +
                        (info.targetFps > 0
                            ? std::to_string(info.targetFps) + " fps"
                            : std::string("auto")) +
                        " / max presented " +
                        (info.maxPresentedFps < 0
                            ? std::string("auto")
                            : info.maxPresentedFps == 0
                                ? std::string("off")
                                : std::to_string(info.maxPresentedFps) + " fps"));
                }
            } else if (item == "overhead") {
                if (detail == 0)
                    addLine(formatDouble(info.overheadMs, "%.2f") + " ms");
                else if (detail == 1)
                    addLine("overhead " + formatDouble(info.overheadMs, "%.2f") +
                        " ms");
                else
                    addLine("layer overhead " +
                        formatDouble(info.overheadMs, "%.2f") + " ms");
            }
            // "graph" has no text segment; renderOverlayFrame draws it.
        }
        return segments;
    }

    bool hasOverlayGraph(const openfg::config::OverlayOptions& options) {
        return std::find(options.items.begin(), options.items.end(), "graph") !=
            options.items.end();
    }

    uint32_t parseColorChannel(uint32_t color, uint32_t shift) {
        return (color >> shift) & 0xffu;
    }

    void writePixel(std::vector<uint8_t>& rgba, uint32_t width,
        uint32_t height, uint32_t x, uint32_t y, uint32_t color) {
        if (x >= width || y >= height)
            return;
        const size_t offset = (static_cast<size_t>(y) * width + x) * 4;
        rgba[offset + 0] = static_cast<uint8_t>(parseColorChannel(color, 24));
        rgba[offset + 1] = static_cast<uint8_t>(parseColorChannel(color, 16));
        rgba[offset + 2] = static_cast<uint8_t>(parseColorChannel(color, 8));
        rgba[offset + 3] = static_cast<uint8_t>(parseColorChannel(color, 0));
    }

    std::vector<std::string> splitOverlayLines(const std::string& text) {
        std::vector<std::string> lines;
        size_t start = 0;
        while (true) {
            const size_t newline = text.find('\n', start);
            if (newline == std::string::npos) {
                lines.push_back(text.substr(start));
                break;
            }
            lines.push_back(text.substr(start, newline - start));
            start = newline + 1;
        }
        return lines;
    }

    template <typename SetPixel>
    void drawGlyphLines(const std::vector<std::string>& lines,
        uint32_t scale, const std::string& font, uint32_t originX,
        uint32_t originY, SetPixel setPixel) {
        const bool compact = useCompactFont(font);
        const uint32_t glyphWidth = compact ? kCompactWidth : kPixelWidth;
        const uint32_t glyphHeightValue = compact ? kCompactHeight : kPixelHeight;
        const uint32_t advance = (glyphWidth + 1) * scale;
        const uint32_t lineStep = (glyphHeightValue + 1) * scale;
        for (size_t lineIndex = 0; lineIndex < lines.size(); lineIndex++) {
            const auto& line = lines[lineIndex];
            for (size_t i = 0; i < line.size(); i++) {
                if (line[i] == ' ')
                    continue;
                std::array<uint8_t, 8> rows{};
                if (compact) {
                    const auto* glyph = findCompactGlyph(line[i]);
                    if (!glyph)
                        continue;
                    for (uint32_t row = 0; row < kCompactHeight; row++)
                        rows[row] = glyph->rows[row];
                } else {
                    const auto* glyph = findPixelGlyph(line[i]);
                    if (!glyph)
                        continue;
                    for (uint32_t row = 0; row < kPixelHeight; row++)
                        rows[row] = glyph->rows[row];
                }
                for (uint32_t y = 0; y < glyphHeightValue * scale; y++) {
                    const uint8_t bits = rows[y / scale];
                    for (uint32_t x = 0; x < glyphWidth * scale; x++) {
                        if (!((bits >> (glyphWidth - 1 - x / scale)) & 1))
                            continue;
                        setPixel(originX + static_cast<uint32_t>(i) * advance + x,
                            originY + static_cast<uint32_t>(lineIndex) * lineStep + y);
                    }
                }
            }
        }
    }

    bool useCompactFont(const std::string& font) {
        return font == "compact";
    }

    uint32_t glyphHeight(const std::string& font) {
        return useCompactFont(font) ? kCompactHeight : kPixelHeight;
    }

    const PixelGlyph* findPixelGlyph(char character) {
        for (const auto& glyph : kPixelGlyphs) {
            if (glyph.character == character)
                return &glyph;
        }
        return nullptr;
    }

    const CompactGlyph* findCompactGlyph(char character) {
        const char upper = static_cast<char>(
            std::toupper(static_cast<unsigned char>(character)));
        for (const auto& glyph : kCompactGlyphs) {
            if (glyph.character == upper)
                return &glyph;
        }
        return nullptr;
    }

} // namespace

OverlayText drawOverlayText(const std::string& text, uint32_t scale,
                            const std::string& font) {
    scale = std::max(1u, scale);
    const bool compact = useCompactFont(font);
    const uint32_t glyphWidth = compact ? kCompactWidth : kPixelWidth;
    const uint32_t glyphHeightValue = compact ? kCompactHeight : kPixelHeight;
    std::vector<std::string_view> lines;
    std::string_view view{text};
    size_t start = 0;
    while (true) {
        const size_t newline = view.find('\n', start);
        lines.push_back(view.substr(start,
            newline == std::string_view::npos ? std::string_view::npos
                                              : newline - start));
        if (newline == std::string_view::npos)
            break;
        start = newline + 1;
    }
    size_t columns = 0;
    for (const auto line : lines)
        columns = std::max(columns, line.size());
    if (columns == 0)
        columns = 1;

    OverlayText out;
    out.width = static_cast<uint32_t>(
        ((columns * (glyphWidth + 1) - 1 + 2 * kPadding)) * scale);
    out.height = static_cast<uint32_t>(
        ((lines.size() * glyphHeightValue + (lines.size() - 1) +
          2 * kPadding)) * scale);
    out.ink.assign(static_cast<size_t>(out.width) * out.height, 0);

    const uint32_t advance = (glyphWidth + 1) * scale;
    const uint32_t lineStep = (glyphHeightValue + 1) * scale;
    const uint32_t leftPad = kPadding * scale;
    const uint32_t topPad = kPadding * scale;

    for (size_t lineIndex = 0; lineIndex < lines.size(); lineIndex++) {
        const auto line = lines[lineIndex];
        for (size_t i = 0; i < line.size(); i++) {
            if (line[i] == ' ')
                continue;
            std::array<uint8_t, 8> rows{};
            if (compact) {
                const auto* glyph = findCompactGlyph(line[i]);
                if (!glyph)
                    continue;
                for (uint32_t row = 0; row < kCompactHeight; row++)
                    rows[row] = glyph->rows[row];
            } else {
                const auto* glyph = findPixelGlyph(line[i]);
                if (!glyph)
                    continue;
                for (uint32_t row = 0; row < kPixelHeight; row++)
                    rows[row] = glyph->rows[row];
            }
            for (uint32_t y = 0; y < glyphHeightValue * scale; y++) {
                const uint8_t bits = rows[y / scale];
                for (uint32_t x = 0; x < glyphWidth * scale; x++) {
                    if (!((bits >> (glyphWidth - 1 - x / scale)) & 1))
                        continue;
                    const uint32_t column = leftPad +
                        static_cast<uint32_t>(i) * advance + x;
                    const uint32_t row = topPad +
                        static_cast<uint32_t>(lineIndex) * lineStep + y;
                    if (column < out.width && row < out.height)
                        out.ink[static_cast<size_t>(row) * out.width + column] = 1;
                }
            }
        }
    }
    return out;
}

OverlayTelemetry computeOverlayTelemetry(
    const std::vector<double>& frameIntervalsMs) {
    OverlayTelemetry result;
    result.samples = frameIntervalsMs.size();
    if (frameIntervalsMs.empty())
        return result;

    std::vector<double> sorted = frameIntervalsMs;
    std::sort(sorted.begin(), sorted.end());
    auto percentile = [&](double fraction) {
        const size_t index = std::min(sorted.size() - 1,
            static_cast<size_t>(fraction *
                static_cast<double>(sorted.size() - 1)));
        return sorted[index];
    };
    result.p50Ms = percentile(0.50);
    result.p95Ms = percentile(0.95);
    result.p99Ms = percentile(0.99);
    auto lowFps = [&](double fraction) {
        size_t count = static_cast<size_t>(
            std::ceil(fraction * static_cast<double>(sorted.size())));
        count = std::clamp<size_t>(count, 1, sorted.size());
        double total = 0.0;
        for (size_t i = sorted.size() - count; i < sorted.size(); i++)
            total += sorted[i];
        return total > 0.0
            ? static_cast<double>(count) * 1000.0 / total : 0.0;
    };
    result.low1Fps = lowFps(0.01);
    result.low01Fps = lowFps(0.001);
    double jitterTotal = 0.0;
    for (size_t i = 1; i < frameIntervalsMs.size(); i++)
        jitterTotal += std::abs(frameIntervalsMs[i] - frameIntervalsMs[i - 1]);
    result.jitterMs = frameIntervalsMs.size() > 1
        ? jitterTotal / static_cast<double>(frameIntervalsMs.size() - 1)
        : 0.0;
    return result;
}

std::string formatOverlayText(const OverlayInfo& info,
    const openfg::config::OverlayOptions& options, uint32_t real,
    uint32_t generated, const OverlayTelemetry& telemetry) {
    const auto segments = buildOverlaySegments(
        info, options, real, generated, telemetry);
    if (segments.empty())
        return {};
    const std::string separator = options.singleLine ? " | " : "\n";
    std::string text;
    for (size_t i = 0; i < segments.size(); i++) {
        if (i)
            text += separator;
        text += segments[i];
    }
    return text;
}

OverlayImage renderOverlayFrame(const OverlayInfo& info,
    const openfg::config::OverlayOptions& options, uint32_t real,
    uint32_t generated, const OverlayTelemetry& telemetry,
    const openfg::config::OverlayTheme& theme,
    const std::vector<double>& frameHistory, uint32_t scale) {
    OverlayImage image;
    const bool graph = hasOverlayGraph(options);
    const std::string text = formatOverlayText(
        info, options, real, generated, telemetry);
    if (text.empty() && !graph)
        return image;

    scale = scale > 0 ? scale : (options.size > 0 ? options.size : 2);
    scale = std::max(1u, scale);
    const bool compact = useCompactFont(options.font);
    const uint32_t glyphWidth = compact ? kCompactWidth : kPixelWidth;
    const uint32_t glyphHeightValue = compact ? kCompactHeight : kPixelHeight;
    const std::vector<std::string> lines = text.empty()
        ? std::vector<std::string>{} : splitOverlayLines(text);
    size_t columns = 0;
    for (const auto& line : lines)
        columns = std::max(columns, line.size());

    const uint32_t textInnerWidth = columns > 0
        ? ((static_cast<uint32_t>(columns) * (glyphWidth + 1) - 1) * scale)
        : 0;
    const uint32_t textInnerHeight = lines.empty() ? 0
        : (static_cast<uint32_t>(
            lines.size() * glyphHeightValue + (lines.size() - 1)) * scale);
    const uint32_t graphHeight = graph ? 12 * scale : 0;
    const uint32_t graphWidth = graph
        ? std::max<uint32_t>(textInnerWidth, 60 * scale) : 0;
    const uint32_t innerWidth = std::max(textInnerWidth, graphWidth);
    const uint32_t gap = graph && textInnerHeight > 0 ? 2 * scale : 0;
    const uint32_t padding = kPadding * scale;
    image.width = innerWidth + 2 * padding;
    image.height = 2 * padding + textInnerHeight + gap + graphHeight;
    if (image.width == 0 || image.height == 0)
        return image;

    image.rgba.resize(
        static_cast<size_t>(image.width) * image.height * 4);
    for (uint32_t y = 0; y < image.height; y++) {
        for (uint32_t x = 0; x < image.width; x++)
            writePixel(image.rgba, image.width, image.height, x, y,
                theme.background);
    }
    if (!lines.empty()) {
        drawGlyphLines(lines, scale, options.font, padding, padding,
            [&](uint32_t x, uint32_t y) {
                writePixel(image.rgba, image.width, image.height, x, y,
                    theme.text);
            });
    }
    if (graph) {
        // Dotmap: one dot per time slot at the frame's relative height.
        const uint32_t graphTop = padding + textInnerHeight + gap;
        const uint32_t columns = graphWidth / scale;
        const uint32_t rows = 12;
        if (!frameHistory.empty() && columns > 0 && rows > 0) {
            const size_t sampleCount = std::min<size_t>(
                frameHistory.size(), columns);
            const size_t first = frameHistory.size() - sampleCount;
            double minMs = frameHistory[first];
            double maxMs = frameHistory[first];
            for (size_t i = first + 1; i < frameHistory.size(); i++) {
                minMs = std::min(minMs, frameHistory[i]);
                maxMs = std::max(maxMs, frameHistory[i]);
            }
            const double range = maxMs - minMs;
            const uint32_t firstColumn = columns -
                static_cast<uint32_t>(sampleCount);
            auto drawLine = [&](uint32_t x0, uint32_t y0,
                                uint32_t x1, uint32_t y1) {
                int x = static_cast<int>(x0);
                int y = static_cast<int>(y0);
                const int endX = static_cast<int>(x1);
                const int endY = static_cast<int>(y1);
                const int dx = std::abs(endX - x);
                const int dy = -std::abs(endY - y);
                const int sx = x < endX ? 1 : -1;
                const int sy = y < endY ? 1 : -1;
                int error = dx + dy;
                while (true) {
                    if (x >= 0 && y >= 0)
                        writePixel(image.rgba, image.width, image.height,
                            static_cast<uint32_t>(x),
                            static_cast<uint32_t>(y), theme.graph);
                    if (x == endX && y == endY)
                        break;
                    const int doubled = error * 2;
                    if (doubled >= dy) {
                        error += dy;
                        x += sx;
                    }
                    if (doubled <= dx) {
                        error += dx;
                        y += sy;
                    }
                }
            };
            bool havePrevious = false;
            uint32_t previousX = 0;
            uint32_t previousY = 0;
            for (size_t i = 0; i < sampleCount; i++) {
                const double value = frameHistory[first + i];
                const double norm = range > 0.001
                    ? std::clamp((value - minMs) / range, 0.0, 1.0)
                    : 0.0;
                const uint32_t row = static_cast<uint32_t>(std::lround(
                    norm * static_cast<double>(rows - 1)));
                const uint32_t pointX = padding +
                    (firstColumn + static_cast<uint32_t>(i)) * scale +
                    scale / 2;
                const uint32_t pointY = graphTop +
                    (rows - 1 - row) * scale + scale / 2;
                if (havePrevious) {
                    drawLine(previousX, previousY, pointX, pointY);
                } else {
                    writePixel(image.rgba, image.width, image.height,
                        pointX, pointY, theme.graph);
                }
                previousX = pointX;
                previousY = pointY;
                havePrevious = true;
            }
        }
    }
    return image;
}

bool queueFamilySupportsOverlay(VkQueueFlags flags) {
    return (flags & VK_QUEUE_GRAPHICS_BIT) != 0;
}

void Overlay::frame(
    const LayerDeviceFns& fns,
    uint32_t generated,
    VkFormat format,
    VkExtent2D extent,
    const std::vector<VkImage>& images,
    const OverlayInfo& info,
    const openfg::config::OverlayOptions& options
) {
    const auto now = std::chrono::steady_clock::now();
    if (m_lastFrameSample != std::chrono::steady_clock::time_point{}) {
        const double frameMs =
            std::chrono::duration<double, std::milli>(
                now - m_lastFrameSample).count();
        if (frameMs > 0.0 && frameMs < 500.0) {
            m_frameHistory.push_back(frameMs);
            while (m_frameHistory.size() > 600)
                m_frameHistory.pop_front();
        } else if (frameMs >= 500.0) {
            m_frameHistory.clear();
        }
    }
    m_lastFrameSample = now;
    if (m_rateSince == std::chrono::steady_clock::time_point{}) {
        m_rateSince = now;
        m_windowReal = 0;
        m_windowGenerated = 0;
    }
    m_windowReal++;
    m_windowGenerated += generated;
    const double elapsed =
        std::chrono::duration<double>(now - m_rateSince).count();
    if (elapsed >= 1.0) {
        m_lastReal = static_cast<uint32_t>(std::lround(
            static_cast<double>(m_windowReal) / elapsed));
        m_lastGenerated = static_cast<uint32_t>(std::lround(
            static_cast<double>(m_windowGenerated) / elapsed));
        m_windowReal = 0;
        m_windowGenerated = 0;
        m_rateSince = now;
        m_dirty = true;
    }

    if (m_enabled != info.enabled) {
        m_enabled = info.enabled;
        m_dirty = true;
    }
    const bool infoChanged =
        m_lastInfo.paused != info.paused ||
        m_lastInfo.generating != info.generating ||
        m_lastInfo.performanceMode != info.performanceMode ||
        m_lastInfo.videoSafe != info.videoSafe ||
        m_lastInfo.crossGpu != info.crossGpu ||
        m_lastInfo.vrrCapable != info.vrrCapable ||
        m_lastInfo.vrrEnabled != info.vrrEnabled ||
        m_lastInfo.multiplier != info.multiplier ||
        m_lastInfo.fillFps != info.fillFps ||
        m_lastInfo.targetFps != info.targetFps ||
        m_lastInfo.maxPresentedFps != info.maxPresentedFps ||
        m_lastInfo.generator != info.generator ||
        m_lastInfo.pacing != info.pacing;
    m_lastInfo = info;
    if (!m_haveState || infoChanged) {
        m_haveState = true;
        m_dirty = true;
    }
    if (!m_haveOptions || !(m_lastOptions == options)) {
        m_lastOptions = options;
        m_haveOptions = true;
        if (!m_themeLoaded || m_themeId != options.theme) {
            const auto loaded =
                openfg::config::loadOverlayTheme(options.theme);
            m_theme = loaded.theme;
            m_themeId = options.theme;
            m_themeLoaded = true;
            if (!loaded.error.empty()) {
                std::fprintf(stderr, "[openfg] overlay theme: %s; using "
                    "the default palette\n", loaded.error.c_str());
            }
        }
        m_dirty = true;
    }
    if (m_lastExtent.width != extent.width ||
        m_lastExtent.height != extent.height) {
        m_lastExtent = extent;
        m_dirty = true;
    }
    if (!m_enabled || !m_dirty)
        return;

    const std::vector<double> history(
        m_frameHistory.begin(), m_frameHistory.end());
    m_telemetry = computeOverlayTelemetry(history);
    const uint32_t scale = options.size > 0
        ? options.size
        : std::max(2u, extent.height / 360u);
    const auto image = renderOverlayFrame(m_lastInfo, m_lastOptions,
        m_lastReal, m_lastGenerated, m_telemetry, m_theme, history, scale);
    if (image.width == 0 || image.height == 0 ||
        image.width > extent.width || image.height > extent.height) {
        m_image = {};
        m_dirty = false;
        return;
    }

    const uint32_t autoMargin = glyphHeight(options.font) * scale;
    uint32_t margin = options.margin > 0 ? options.margin : autoMargin;
    const uint32_t maxMarginX = (extent.width - image.width) / 2;
    const uint32_t maxMarginY = (extent.height - image.height) / 2;
    const uint32_t marginX = std::min(margin, maxMarginX);
    const uint32_t marginY = std::min(margin, maxMarginY);
    const auto& position = options.position;
    uint32_t x = marginX;
    uint32_t y = marginY;
    if (position.find("center") != std::string::npos) {
        x = (extent.width - image.width) / 2;
        if (position.find("middle") != std::string::npos)
            y = (extent.height - image.height) / 2;
        else if (position.find("bottom") != std::string::npos)
            y = extent.height - image.height - marginY;
    } else {
        if (position.find("right") != std::string::npos)
            x = extent.width - image.width - marginX;
        if (position.find("middle") != std::string::npos)
            y = (extent.height - image.height) / 2;
        else if (position.find("bottom") != std::string::npos)
            y = extent.height - image.height - marginY;
    }
    m_rect[0] = static_cast<float>(x);
    m_rect[1] = static_cast<float>(y);
    m_rect[2] = static_cast<float>(image.width);
    m_rect[3] = static_cast<float>(image.height);
    m_opacity = static_cast<float>(std::min(100u, options.opacity)) / 100.0f;

    const size_t size = image.rgba.size();
    if (!createBuffer(fns, size)) {
        m_image = {};
        m_dirty = false;
        return;
    }
    std::memcpy(m_pixels, image.rgba.data(), size);
    if (const auto flush = reinterpret_cast<PFN_vkFlushMappedMemoryRanges>(
            fns.gdpa(fns.device, "vkFlushMappedMemoryRanges"))) {
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = m_memory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        flush(fns.device, 1, &range);
    }

    if (!m_graphicsReady || m_graphicsFormat != format ||
        m_graphicsExtent.width != extent.width ||
        m_graphicsExtent.height != extent.height ||
        m_graphicsImages != images) {
        if (!createGraphics(fns, format, extent, images)) {
            m_image = {};
            m_dirty = false;
            return;
        }
    }
    m_image.width = image.width;
    m_image.height = image.height;
    m_dirty = false;
}

bool Overlay::createBuffer(const LayerDeviceFns& fns, VkDeviceSize size) {
    if (m_size >= size)
        return true;
    if (m_buffer && fns.deviceWaitIdle)
        fns.deviceWaitIdle(fns.device);
    destroyBuffer(fns);
    const auto get = [&fns](const char* name) { return fns.gdpa(fns.device, name); };
    const auto createBufferFn = reinterpret_cast<PFN_vkCreateBuffer>(
        get("vkCreateBuffer"));
    const auto requirementsOf = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
        get("vkGetBufferMemoryRequirements"));
    const auto bind = reinterpret_cast<PFN_vkBindBufferMemory>(
        get("vkBindBufferMemory"));
    const auto map = reinterpret_cast<PFN_vkMapMemory>(get("vkMapMemory"));
    const auto createView = reinterpret_cast<PFN_vkCreateBufferView>(
        get("vkCreateBufferView"));
    if (!createBufferFn || !requirementsOf || !bind || !map || !createView)
        return false;

    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    if (createBufferFn(fns.device, &info, nullptr, &m_buffer) != VK_SUCCESS)
        return false;
    VkMemoryRequirements requirements{};
    requirementsOf(fns.device, m_buffer, &requirements);

    VkPhysicalDeviceMemoryProperties memory{};
    fns.getPhysDevMemoryProperties(fns.physdev, &memory);
    constexpr VkMemoryPropertyFlags wantedFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = UINT32_MAX;
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
        if ((requirements.memoryTypeBits & (1u << i)) &&
            (memory.memoryTypes[i].propertyFlags & wantedFlags) == wantedFlags) {
            allocate.memoryTypeIndex = i;
            break;
        }
    }
    if (allocate.memoryTypeIndex == UINT32_MAX ||
        fns.allocateMemory(fns.device, &allocate, nullptr, &m_memory) != VK_SUCCESS ||
        bind(fns.device, m_buffer, m_memory, 0) != VK_SUCCESS ||
        map(fns.device, m_memory, 0, VK_WHOLE_SIZE, 0, &m_pixels) != VK_SUCCESS) {
        destroyBuffer(fns);
        return false;
    }
    VkBufferViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
    viewInfo.buffer = m_buffer;
    viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    viewInfo.offset = 0;
    viewInfo.range = VK_WHOLE_SIZE;
    if (createView(fns.device, &viewInfo, nullptr, &m_bufferView) != VK_SUCCESS) {
        destroyBuffer(fns);
        return false;
    }
    m_size = size;
    if (m_graphicsReady)
        updateDescriptor(fns);
    return true;
}

void Overlay::updateDescriptor(const LayerDeviceFns& fns) {
    if (!m_descriptorSet || !m_bufferView)
        return;
    const auto update = reinterpret_cast<PFN_vkUpdateDescriptorSets>(
        fns.gdpa(fns.device, "vkUpdateDescriptorSets"));
    if (!update)
        return;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = m_descriptorSet;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    write.pTexelBufferView = &m_bufferView;
    update(fns.device, 1, &write, 0, nullptr);
}

void Overlay::destroyBuffer(const LayerDeviceFns& fns) {
    const auto get = [&fns](const char* name) { return fns.gdpa(fns.device, name); };
    if (m_bufferView) {
        const auto destroyView = reinterpret_cast<PFN_vkDestroyBufferView>(
            get("vkDestroyBufferView"));
        if (destroyView)
            destroyView(fns.device, m_bufferView, nullptr);
        m_bufferView = {};
    }
    if (m_buffer) {
        const auto destroyBufferFn = reinterpret_cast<PFN_vkDestroyBuffer>(
            get("vkDestroyBuffer"));
        if (destroyBufferFn)
            destroyBufferFn(fns.device, m_buffer, nullptr);
    }
    // Also unmaps it.
    if (m_memory)
        fns.freeMemory(fns.device, m_memory, nullptr);
    m_buffer = {};
    m_memory = {};
    m_size = 0;
    m_pixels = nullptr;
}

bool Overlay::rebuildFramebuffers(const LayerDeviceFns& fns) {
    const auto get = [&fns](const char* name) { return fns.gdpa(fns.device, name); };
    const auto createImageView = reinterpret_cast<PFN_vkCreateImageView>(
        get("vkCreateImageView"));
    const auto destroyImageView = reinterpret_cast<PFN_vkDestroyImageView>(
        get("vkDestroyImageView"));
    const auto createFramebuffer = reinterpret_cast<PFN_vkCreateFramebuffer>(
        get("vkCreateFramebuffer"));
    const auto destroyFramebuffer = reinterpret_cast<PFN_vkDestroyFramebuffer>(
        get("vkDestroyFramebuffer"));
    if (!createImageView || !destroyImageView || !createFramebuffer ||
        !destroyFramebuffer)
        return false;
    for (VkFramebuffer framebuffer : m_framebuffers) {
        if (framebuffer)
            destroyFramebuffer(fns.device, framebuffer, nullptr);
    }
    m_framebuffers.clear();
    for (VkImageView view : m_imageViews) {
        if (view)
            destroyImageView(fns.device, view, nullptr);
    }
    m_imageViews.clear();
    m_imageViews.resize(m_graphicsImages.size(), VkImageView{});
    m_framebuffers.resize(m_graphicsImages.size(), VkFramebuffer{});
    for (size_t i = 0; i < m_graphicsImages.size(); i++) {
        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = m_graphicsImages[i];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = m_graphicsFormat;
        viewInfo.subresourceRange = {
            VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1
        };
        if (createImageView(fns.device, &viewInfo, nullptr,
                &m_imageViews[i]) != VK_SUCCESS)
            return false;
        VkFramebufferCreateInfo framebufferInfo{};
        framebufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebufferInfo.renderPass = m_renderPass;
        framebufferInfo.attachmentCount = 1;
        framebufferInfo.pAttachments = &m_imageViews[i];
        framebufferInfo.width = m_graphicsExtent.width;
        framebufferInfo.height = m_graphicsExtent.height;
        framebufferInfo.layers = 1;
        if (createFramebuffer(fns.device, &framebufferInfo, nullptr,
                &m_framebuffers[i]) != VK_SUCCESS)
            return false;
    }
    return true;
}

bool Overlay::createGraphics(const LayerDeviceFns& fns, VkFormat format,
                             VkExtent2D extent,
                             const std::vector<VkImage>& images) {
    destroyGraphics(fns);
    if (!fns.gdpa || images.empty())
        return false;
    const auto get = [&fns](const char* name) { return fns.gdpa(fns.device, name); };
    const auto createShaderModule = reinterpret_cast<PFN_vkCreateShaderModule>(
        get("vkCreateShaderModule"));
    const auto destroyShaderModule = reinterpret_cast<PFN_vkDestroyShaderModule>(
        get("vkDestroyShaderModule"));
    const auto createDescriptorSetLayout =
        reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(
            get("vkCreateDescriptorSetLayout"));
    const auto destroyDescriptorSetLayout =
        reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
            get("vkDestroyDescriptorSetLayout"));
    const auto createPipelineLayout = reinterpret_cast<PFN_vkCreatePipelineLayout>(
        get("vkCreatePipelineLayout"));
    const auto destroyPipelineLayout = reinterpret_cast<PFN_vkDestroyPipelineLayout>(
        get("vkDestroyPipelineLayout"));
    const auto createGraphicsPipelines =
        reinterpret_cast<PFN_vkCreateGraphicsPipelines>(
            get("vkCreateGraphicsPipelines"));
    const auto destroyPipeline = reinterpret_cast<PFN_vkDestroyPipeline>(
        get("vkDestroyPipeline"));
    const auto createRenderPass = reinterpret_cast<PFN_vkCreateRenderPass>(
        get("vkCreateRenderPass"));
    const auto destroyRenderPass = reinterpret_cast<PFN_vkDestroyRenderPass>(
        get("vkDestroyRenderPass"));
    const auto createDescriptorPool = reinterpret_cast<PFN_vkCreateDescriptorPool>(
        get("vkCreateDescriptorPool"));
    const auto destroyDescriptorPool = reinterpret_cast<PFN_vkDestroyDescriptorPool>(
        get("vkDestroyDescriptorPool"));
    const auto allocateDescriptorSets =
        reinterpret_cast<PFN_vkAllocateDescriptorSets>(
            get("vkAllocateDescriptorSets"));
    const auto cmdBeginRenderPass = reinterpret_cast<PFN_vkCmdBeginRenderPass>(
        get("vkCmdBeginRenderPass"));
    const auto cmdEndRenderPass = reinterpret_cast<PFN_vkCmdEndRenderPass>(
        get("vkCmdEndRenderPass"));
    const auto cmdBindPipeline = reinterpret_cast<PFN_vkCmdBindPipeline>(
        get("vkCmdBindPipeline"));
    const auto cmdBindDescriptorSets = reinterpret_cast<PFN_vkCmdBindDescriptorSets>(
        get("vkCmdBindDescriptorSets"));
    const auto cmdPushConstants = reinterpret_cast<PFN_vkCmdPushConstants>(
        get("vkCmdPushConstants"));
    const auto cmdSetViewport = reinterpret_cast<PFN_vkCmdSetViewport>(
        get("vkCmdSetViewport"));
    const auto cmdSetScissor = reinterpret_cast<PFN_vkCmdSetScissor>(
        get("vkCmdSetScissor"));
    const auto cmdDraw = reinterpret_cast<PFN_vkCmdDraw>(get("vkCmdDraw"));
    if (!createShaderModule || !destroyShaderModule ||
        !createDescriptorSetLayout || !destroyDescriptorSetLayout ||
        !createPipelineLayout || !destroyPipelineLayout ||
        !createGraphicsPipelines || !destroyPipeline ||
        !createRenderPass || !destroyRenderPass ||
        !createDescriptorPool || !destroyDescriptorPool ||
        !allocateDescriptorSets || !cmdBeginRenderPass ||
        !cmdEndRenderPass || !cmdBindPipeline ||
        !cmdBindDescriptorSets || !cmdPushConstants ||
        !cmdSetViewport || !cmdSetScissor || !cmdDraw)
        return false;

    const auto vertShader = openfg::embeddedShader("overlay_vert");
    const auto fragShader = openfg::embeddedShader("overlay_frag");
    if (vertShader.empty() || fragShader.empty() || !m_bufferView)
        return false;

    VkShaderModule vertModule{};
    VkShaderModule fragModule{};
    auto destroyModules = [&] {
        if (vertModule)
            destroyShaderModule(fns.device, vertModule, nullptr);
        if (fragModule)
            destroyShaderModule(fns.device, fragModule, nullptr);
        vertModule = {};
        fragModule = {};
    };
    VkShaderModuleCreateInfo moduleInfo{};
    moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    moduleInfo.codeSize = vertShader.size() * sizeof(uint32_t);
    moduleInfo.pCode = vertShader.data();
    if (createShaderModule(fns.device, &moduleInfo, nullptr, &vertModule) !=
        VK_SUCCESS)
        return false;
    moduleInfo.codeSize = fragShader.size() * sizeof(uint32_t);
    moduleInfo.pCode = fragShader.data();
    if (createShaderModule(fns.device, &moduleInfo, nullptr, &fragModule) !=
        VK_SUCCESS) {
        destroyModules();
        return false;
    }

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo setInfo{};
    setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    setInfo.bindingCount = 1;
    setInfo.pBindings = &binding;
    if (createDescriptorSetLayout(fns.device, &setInfo, nullptr,
            &m_setLayout) != VK_SUCCESS) {
        destroyModules();
        return false;
    }
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT |
        VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = 32;
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &m_setLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (createPipelineLayout(fns.device, &layoutInfo, nullptr,
            &m_pipelineLayout) != VK_SUCCESS) {
        destroyModules();
        destroyGraphics(fns);
        return false;
    }

    VkAttachmentDescription attachment{};
    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo renderPassInfo{};
    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    renderPassInfo.attachmentCount = 1;
    renderPassInfo.pAttachments = &attachment;
    renderPassInfo.subpassCount = 1;
    renderPassInfo.pSubpasses = &subpass;
    renderPassInfo.dependencyCount = 1;
    renderPassInfo.pDependencies = &dependency;
    if (createRenderPass(fns.device, &renderPassInfo, nullptr,
            &m_renderPass) != VK_SUCCESS) {
        destroyModules();
        destroyGraphics(fns);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertModule;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragModule;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.blendEnable = VK_TRUE;
    blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
    blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
        VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &blendAttachment;
    const VkDynamicState dynamicStates[2] = {
        VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR
    };
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;
    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &assembly;
    pipelineInfo.pViewportState = &viewport;
    pipelineInfo.pRasterizationState = &raster;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pColorBlendState = &blend;
    pipelineInfo.pDynamicState = &dynamic;
    pipelineInfo.layout = m_pipelineLayout;
    pipelineInfo.renderPass = m_renderPass;
    pipelineInfo.subpass = 0;
    const VkResult pipelineResult = createGraphicsPipelines(
        fns.device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_pipeline);
    destroyModules();
    if (pipelineResult != VK_SUCCESS) {
        destroyGraphics(fns);
        return false;
    }

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    poolSize.descriptorCount = 1;
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (createDescriptorPool(fns.device, &poolInfo, nullptr,
            &m_descriptorPool) != VK_SUCCESS) {
        destroyGraphics(fns);
        return false;
    }
    VkDescriptorSetAllocateInfo allocateSet{};
    allocateSet.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocateSet.descriptorPool = m_descriptorPool;
    allocateSet.descriptorSetCount = 1;
    allocateSet.pSetLayouts = &m_setLayout;
    if (allocateDescriptorSets(fns.device, &allocateSet,
            &m_descriptorSet) != VK_SUCCESS) {
        destroyGraphics(fns);
        return false;
    }

    m_graphicsFormat = format;
    m_graphicsExtent = extent;
    m_graphicsImages = images;
    m_cmdBeginRenderPass = cmdBeginRenderPass;
    m_cmdEndRenderPass = cmdEndRenderPass;
    m_cmdBindPipeline = cmdBindPipeline;
    m_cmdBindDescriptorSets = cmdBindDescriptorSets;
    m_cmdPushConstants = cmdPushConstants;
    m_cmdSetViewport = cmdSetViewport;
    m_cmdSetScissor = cmdSetScissor;
    m_cmdDraw = cmdDraw;
    if (!rebuildFramebuffers(fns)) {
        destroyGraphics(fns);
        return false;
    }
    m_graphicsReady = true;
    updateDescriptor(fns);
    return true;
}

void Overlay::destroyGraphics(const LayerDeviceFns& fns) {
    if (!fns.gdpa)
        return;
    if (fns.deviceWaitIdle)
        fns.deviceWaitIdle(fns.device);
    const auto get = [&fns](const char* name) { return fns.gdpa(fns.device, name); };
    const auto destroyFramebuffer = reinterpret_cast<PFN_vkDestroyFramebuffer>(
        get("vkDestroyFramebuffer"));
    const auto destroyImageView = reinterpret_cast<PFN_vkDestroyImageView>(
        get("vkDestroyImageView"));
    if (destroyFramebuffer) {
        for (VkFramebuffer framebuffer : m_framebuffers) {
            if (framebuffer)
                destroyFramebuffer(fns.device, framebuffer, nullptr);
        }
    }
    if (destroyImageView) {
        for (VkImageView view : m_imageViews) {
            if (view)
                destroyImageView(fns.device, view, nullptr);
        }
    }
    m_framebuffers.clear();
    m_imageViews.clear();
    const auto destroyPipeline = reinterpret_cast<PFN_vkDestroyPipeline>(
        get("vkDestroyPipeline"));
    if (destroyPipeline && m_pipeline)
        destroyPipeline(fns.device, m_pipeline, nullptr);
    const auto destroyPipelineLayout = reinterpret_cast<PFN_vkDestroyPipelineLayout>(
        get("vkDestroyPipelineLayout"));
    if (destroyPipelineLayout && m_pipelineLayout)
        destroyPipelineLayout(fns.device, m_pipelineLayout, nullptr);
    const auto destroyDescriptorPool =
        reinterpret_cast<PFN_vkDestroyDescriptorPool>(
            get("vkDestroyDescriptorPool"));
    if (destroyDescriptorPool && m_descriptorPool)
        destroyDescriptorPool(fns.device, m_descriptorPool, nullptr);
    const auto destroySetLayout = reinterpret_cast<PFN_vkDestroyDescriptorSetLayout>(
        get("vkDestroyDescriptorSetLayout"));
    if (destroySetLayout && m_setLayout)
        destroySetLayout(fns.device, m_setLayout, nullptr);
    const auto destroyRenderPass = reinterpret_cast<PFN_vkDestroyRenderPass>(
        get("vkDestroyRenderPass"));
    if (destroyRenderPass && m_renderPass)
        destroyRenderPass(fns.device, m_renderPass, nullptr);
    m_renderPass = {};
    m_setLayout = {};
    m_pipelineLayout = {};
    m_pipeline = {};
    m_descriptorPool = {};
    m_descriptorSet = {};
    m_graphicsFormat = VK_FORMAT_UNDEFINED;
    m_graphicsExtent = {};
    m_graphicsImages.clear();
    m_graphicsReady = false;
    m_cmdBeginRenderPass = nullptr;
    m_cmdEndRenderPass = nullptr;
    m_cmdBindPipeline = nullptr;
    m_cmdBindDescriptorSets = nullptr;
    m_cmdPushConstants = nullptr;
    m_cmdSetViewport = nullptr;
    m_cmdSetScissor = nullptr;
    m_cmdDraw = nullptr;
}

bool Overlay::record(const LayerDeviceFns& fns, VkCommandBuffer cmd,
                     VkImage image) const {
    if (!m_graphicsReady || !visible())
        return false;
    size_t index = m_graphicsImages.size();
    for (size_t i = 0; i < m_graphicsImages.size(); i++) {
        if (m_graphicsImages[i] == image) {
            index = i;
            break;
        }
    }
    if (index >= m_framebuffers.size() || !m_framebuffers[index])
        return false;
    if (!m_cmdBeginRenderPass || !m_cmdEndRenderPass || !m_cmdBindPipeline ||
        !m_cmdBindDescriptorSets || !m_cmdPushConstants ||
        !m_cmdSetViewport || !m_cmdSetScissor || !m_cmdDraw)
        return false;

    VkViewport viewport{};
    viewport.width = static_cast<float>(m_graphicsExtent.width);
    viewport.height = static_cast<float>(m_graphicsExtent.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    if (fns.cmdPipelineBarrier) {
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        fns.cmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 1, &barrier, 0, nullptr, 0, nullptr);
    }
    m_cmdSetViewport(cmd, 0, 1, &viewport);
    VkRect2D scissor{{0, 0}, m_graphicsExtent};
    m_cmdSetScissor(cmd, 0, 1, &scissor);
    VkRenderPassBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.renderPass = m_renderPass;
    begin.framebuffer = m_framebuffers[index];
    begin.renderArea = scissor;
    m_cmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    m_cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
    m_cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
        m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);
    const float push[8] = {
        m_rect[0], m_rect[1], m_rect[2], m_rect[3],
        static_cast<float>(m_graphicsExtent.width),
        static_cast<float>(m_graphicsExtent.height),
        m_opacity, 0.0f
    };
    m_cmdPushConstants(cmd, m_pipelineLayout,
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        0, sizeof(push), push);
    m_cmdDraw(cmd, 6, 1, 0, 0);
    m_cmdEndRenderPass(cmd);
    return true;
}

void Overlay::destroy(const LayerDeviceFns& fns) {
    if (fns.deviceWaitIdle)
        fns.deviceWaitIdle(fns.device);
    destroyGraphics(fns);
    destroyBuffer(fns);
    m_image = {};
    // Keep the rate counters across a swapchain-state reset, but force the
    // text to be rebuilt with fresh resources on the next frame.
    m_dirty = true;
}

} // namespace openfg_layer
