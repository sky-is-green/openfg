/* SPDX-License-Identifier: MIT */

#include "config/theme.hpp"
#include "layer/overlay.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

    bool near(double actual, double expected, double tolerance = 0.001) {
        return std::abs(actual - expected) <= tolerance;
    }

    size_t countColor(const openfg_layer::OverlayImage& image,
        uint32_t color) {
        const uint8_t r = static_cast<uint8_t>((color >> 24) & 0xff);
        const uint8_t g = static_cast<uint8_t>((color >> 16) & 0xff);
        const uint8_t b = static_cast<uint8_t>((color >> 8) & 0xff);
        const uint8_t a = static_cast<uint8_t>(color & 0xff);
        size_t count = 0;
        for (size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
            if (image.rgba[i] == r && image.rgba[i + 1] == g &&
                image.rgba[i + 2] == b && image.rgba[i + 3] == a)
                count++;
        }
        return count;
    }

    bool hasColor(const openfg_layer::OverlayImage& image, uint32_t color) {
        return countColor(image, color) > 0;
    }

}

int main() {
    using namespace openfg_layer;
    using namespace openfg::config;

    // Column formatting and single-line joining.
    OverlayInfo info;
    info.generating = true;
    info.multiplier = 2;
    info.generator = "ffx";
    info.pacing = "adaptive";
    OverlayOptions options;
    options.items = {"fps", "mode", "state"};
    const OverlayTelemetry telemetry{120, 8.3, 9.1, 9.8, 54.0, 25.0, 0.4};
    const std::string stacked =
        formatOverlayText(info, options, 60, 60, telemetry);
    expect(stacked == "60 real + 60 gen = 120\n2x ffx\nrunning",
        "stacked layout formats selected items");
    options.singleLine = true;
    const std::string single =
        formatOverlayText(info, options, 60, 60, telemetry);
    expect(single == "60 real + 60 gen = 120 | 2x ffx | running",
        "single-line mode joins items with pipe separators");

    options.items = {"p99", "low1", "low01"};
    options.detail = "normal";
    info.paused = true;
    const std::string metrics =
        formatOverlayText(info, options, 60, 0, telemetry);
    expect(metrics.find("p99 9.8 ms") != std::string::npos &&
        metrics.find("1% low 54 fps") != std::string::npos &&
        metrics.find("0.1% low 25 fps") != std::string::npos,
        "telemetry items format p99 and low FPS");
    options.detail = "compact";
    const std::string compactMetrics =
        formatOverlayText(info, options, 60, 0, telemetry);
    expect(compactMetrics.find("9.8 ms") != std::string::npos &&
        compactMetrics.find("1% 54 fps") != std::string::npos &&
        compactMetrics.find("0.1% 25 fps") != std::string::npos,
        "compact telemetry items omit long labels");
    options.items = {"p50", "p95", "jitter", "ratio"};
    options.detail = "normal";
    const std::string richMetrics =
        formatOverlayText(info, options, 60, 60, telemetry);
    expect(richMetrics.find("p50 8.3 ms") != std::string::npos &&
        richMetrics.find("p95 9.1 ms") != std::string::npos &&
        richMetrics.find("jitter 0.40 ms") != std::string::npos &&
        richMetrics.find("ratio 2.00x") != std::string::npos,
        "rich telemetry items format percentiles, jitter and ratio");
    options.detail = "detailed";
    const std::string detailedRatio =
        formatOverlayText(info, options, 60, 60, telemetry);
    expect(detailedRatio.find("effective 2.00x (50% generated)") !=
        std::string::npos,
        "detailed ratio shows effective multiplier and generated share");
    const OverlayTelemetry emptyTelemetry;
    options.detail = "compact";
    expect(formatOverlayText(info, options, 60, 0, emptyTelemetry)
        .find("--") != std::string::npos,
        "telemetry items show -- before samples exist");

    options.items = {"graph"};
    expect(formatOverlayText(info, options, 60, 0, telemetry).empty(),
        "graph item adds no text");

    // Telemetry math matches benchmark definitions.
    const auto stats = computeOverlayTelemetry({10.0, 20.0, 30.0, 40.0});
    expect(stats.samples == 4, "telemetry sample count");
    expect(near(stats.p50Ms, 20.0) && near(stats.p95Ms, 30.0) &&
        near(stats.p99Ms, 30.0), "telemetry percentiles");
    expect(near(stats.low1Fps, 25.0) && near(stats.low01Fps, 25.0),
        "telemetry low FPS");
    expect(near(stats.jitterMs, 10.0), "telemetry jitter");

    // User theme parsing and discovery.
    uint32_t color{};
    expect(parseThemeColor("#102030", color) && color == 0x102030ff,
        "6-digit theme color");
    expect(parseThemeColor("#10203080", color) && color == 0x10203080,
        "8-digit theme color");
    std::string colorError;
    expect(!parseThemeColor("102030", color, &colorError) &&
        !colorError.empty(), "color without # rejected");
    expect(!parseThemeColor("#10203", color) &&
        !parseThemeColor("#10203g", color), "invalid colors rejected");

    const auto parsedTheme = parseOverlayTheme(
        "# comment\n[theme]\nname = \"My Theme\"\n"
        "background = \"#102030cc\"\ntext = \"#ffffff\"\n"
        "graph = \"#7ec699ff\"\n", "fallback");
    expect(parsedTheme.error.empty(), "theme text parses");
    expect(parsedTheme.theme.name == "My Theme" &&
        parsedTheme.theme.background == 0x102030cc &&
        parsedTheme.theme.text == 0xffffffff &&
        parsedTheme.theme.graph == 0x7ec699ff,
        "theme values parsed");
    expect(!parseOverlayTheme("mystery = \"#fff\"\n").error.empty(),
        "unknown theme keys rejected");

    const auto directory = std::filesystem::temp_directory_path() /
        ("openfg-theme-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    {
        std::ofstream file(directory / "mine.toml");
        file << "name = \"Mine\"\nbackground = \"#010203ff\"\n"
            "text = \"#f0e0d0ff\"\ngraph = \"#112233ff\"\n";
    }
    setenv("OPENFG_THEMES_DIR", directory.c_str(), 1);
    expect(themesDir() == directory, "themes dir override");
    const auto loadedTheme = loadOverlayTheme("mine");
    expect(loadedTheme.error.empty() && loadedTheme.theme.name == "Mine" &&
        loadedTheme.theme.background == 0x010203ff,
        "theme loads from themes dir");
    const auto listed = listOverlayThemes();
    expect(listed.size() == 1 && listed[0].first == "mine" &&
        listed[0].second == "Mine", "user themes are listed with names");
    expect(loadOverlayTheme("default").theme.background == 0x000000ff,
        "default theme is neutral");
    expect(!loadOverlayTheme("missing").error.empty(),
        "missing theme returns an error");

    // Rendering: custom palette, single line, graph and fallback bounds.
    const OverlayTheme theme{loadedTheme.theme};
    options = OverlayOptions{};
    options.size = 2;
    options.items = {"fps", "frametime"};
    options.singleLine = true;
    const auto singleImage = renderOverlayFrame(
        info, options, 60, 60, telemetry, theme);
    expect(singleImage.width > 0 && singleImage.height > 0 &&
        singleImage.rgba.size() ==
            static_cast<size_t>(singleImage.width) * singleImage.height * 4,
        "render returns RGBA pixels");
    expect(singleImage.rgba[0] == 0x01 && singleImage.rgba[1] == 0x02 &&
        singleImage.rgba[2] == 0x03 && singleImage.rgba[3] == 0xff,
        "background pixel uses theme color");
    expect(hasColor(singleImage, theme.text), "text pixels use theme color");

    options.singleLine = false;
    const auto stackedImage = renderOverlayFrame(
        info, options, 60, 60, telemetry, theme);
    expect(stackedImage.height > singleImage.height &&
        stackedImage.width < singleImage.width,
        "single-line layout is wider and shorter than stacked lines");

    options.items = {"graph"};
    const auto graphImage = renderOverlayFrame(info, options, 60, 60,
        telemetry, theme, {10.0, 20.0, 30.0});
    expect(graphImage.width > 0 && graphImage.height > 0,
        "graph-only overlay renders");
    expect(hasColor(graphImage, theme.graph),
        "graph pixels use theme graph color");
    const size_t graphPixels = countColor(graphImage, theme.graph);
    expect(graphPixels > 3 && graphPixels < 60,
        "frametime graph is a thin line without large dot markers");
    const auto flatGraph = renderOverlayFrame(info, options, 60, 60,
        telemetry, theme, {10.0, 10.0});
    expect(countColor(flatGraph, theme.graph) == 3,
        "two flat points render as one thin line at 2x");
    const auto emptyGraph = renderOverlayFrame(info, options, 60, 60,
        telemetry, theme, {});
    expect(emptyGraph.width > 0 && emptyGraph.height > 0,
        "graph reserves space without history");

    options.items = {"real_fps"};
    options.singleLine = false;
    const auto unknownText = renderOverlayFrame(
        info, options, 60, 0, telemetry, theme);
    expect(unknownText.width > 0, "unknown glyphs fall back safely");

    OverlayOptions defaults;
    const auto defaultImage = renderOverlayFrame(
        info, defaults, 60, 0, telemetry, defaultOverlayTheme(), {}, 1);
    expect(defaultImage.width > 0 && hasColor(defaultImage, 0x000000ff) &&
        hasColor(defaultImage, 0xffffffff),
        "default palette renders black box and white text");

    // Graphics-queue fallback predicate.
    expect(queueFamilySupportsOverlay(VK_QUEUE_GRAPHICS_BIT),
        "graphics queue supports overlay");
    expect(!queueFamilySupportsOverlay(VK_QUEUE_TRANSFER_BIT),
        "transfer-only queue disables overlay");
    expect(!queueFamilySupportsOverlay(0), "empty queue flags disable overlay");

    // Existing mask text API remains available.
    const auto mask = drawOverlayText("A|B\n12", 2, "compact");
    expect(mask.width > 0 && mask.height > 0 && !mask.ink.empty(),
        "mask text renderer still works");

    // Uppercase pixel glyphs (for detailed mode labels such as VRR) render.
    const auto upper = drawOverlayText("VRR", 1, "pixel");
    size_t ink = 0;
    for (const uint8_t pixel : upper.ink)
        ink += pixel != 0;
    expect(ink > 10, "pixel font includes uppercase glyphs for detailed items");

    std::filesystem::remove_all(directory);
    if (failures == 0)
        std::printf("overlay checks passed\n");
    return failures == 0 ? 0 : 1;
}
