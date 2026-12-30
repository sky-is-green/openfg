/* SPDX-License-Identifier: MIT */
// openfg-scaler: capture, upscale and present the companion scaler pipeline.

#include "scaler/capture/test_pattern.hpp"
#include "scaler/capture/raw_file.hpp"
#include "scaler/present/presenter.hpp"
#include "scaler/scaler.hpp"
#include "scaler/upscale/easu.hpp"
#include "scaler/upscale/hybrid.hpp"
#include "scaler/upscale/neural.hpp"
#include "scaler/upscale/plugin_upscaler.hpp"
#include "scaler/upscale/passthrough.hpp"
#include "scaler/vulkan.hpp"

#ifdef OPENFG_SCALER_HAVE_PIPEWIRE
#include "scaler/capture/pipewire.hpp"
#endif

#include "config/config.hpp"
#include "plugin/plugin_registry.hpp"
#include "vkutil/vkutil.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace openfg::scaler;

namespace {

struct Options {
    std::string source{"test"};
    std::string sourceFile;
    std::string capture{"monitor"};
    vk::Extent2D input{1280, 720};
    vk::Extent2D output{};
    vk::Rect2D crop{};
    bool cropSet{false};
    uint32_t scale{2};
    std::string filter{"easu+rcas"};
    bool filterFromCli{false};
    std::string model;
    std::string gate;
    std::string frameGate;
    std::optional<float> frameGateThreshold;
    std::string preset{"balanced"};
    float tileBudget{-1.0F};
    uint32_t gateSmoothing{3};
    float gateHysteresis{0.02F};
    std::optional<float> gateMinScore;
    float gateSceneCut{0.35F};
    float motionThreshold{0.005F};
    float heavyPanSpeed{4.5F};
    uint32_t heavyPanFrames{3};
    uint32_t settleFrames{3};
    float activityMs{120.0F};
    uint32_t tileSize{16};
    float maxNeuralArea{0.06F};
    float flickerWeight{0.0F};
    float detailGain{1.0F};
    float neuralSharpen{0.0F};
    std::string debugCsv;
    std::string debugMotionCsv;
    std::string debugFineCsv;
    float sharpness{4.0F};
    uint64_t frames{0};
    bool headless{false};
    bool fullscreen{false};
    bool vsync{true};
    bool presentTiming{false};
    bool debugTiles{false};
    bool useDmaBuf{true};
    bool forgetToken{false};
    bool clickThrough{false};
    bool noClickThrough{false};
    int monitor{-1};
    bool animate{true};
    std::string gpu{"auto"};
    std::string dump;
    std::string dumpInput;
    std::string recordInput;
    std::string sourceTimestamps;
    uint32_t stats{0};
    bool help{false};
    bool version{false};
};

void usage(const char* argv0)
{
    std::cout
        << "usage: " << argv0 << " [options]\n\n"
        << "Sources:\n"
        << "  --source test|pipewire|file  capture backend (default: test)\n"
        << "  --source-file PATH       raw RGBA8 sequence file/FIFO for --source file\n"
        << "  --source-timestamps PATH timestamp sidecar for --source file replay\n"
        << "  --capture monitor|window  PipeWire source type (default: monitor)\n"
        << "  --input WxH              source resolution (default: 1280x720)\n"
        << "  --crop WxH+X+Y           crop the PipeWire capture\n"
        << "  --static                 freeze the test pattern\n\n"
        << "Output:\n"
        << "  --output WxH             upscaled resolution (default: input x scale)\n"
        << "  --scale N                output = input * N (default: 2)\n"
        << "  --filter easu|easu+rcas|passthrough|neural|hybrid|plugin:<id>\n"
        << "                           spatial filter (default: easu+rcas; neural\n"
        << "                           modes are opt-in and need a model package;\n"
        << "                           plugin:<id> loads an installed upscaler plugin)\n"
        << "  --model PATH.ofg        2x/3x/4x model for --filter neural/hybrid, or\n"
        << "                           plugin option (.param selects ncnn)\n"
        << "  --gate PATH.json        tile gate for hybrid, or plugin option\n"
        << "  --frame-gate PATH.json  optional frame-level abstention gate\n"
        << "  --frame-gate-threshold F reject frames below this probability (default: JSON threshold)\n"
        << "  --preset balanced|quality|low-cost\n"
        << "                           hybrid tile budget (40/50/25%, default balanced)\n"
        << "  --tile-budget N          hybrid tile fraction 0..1 (overrides preset)\n"
        << "  --gate-smoothing N       causal score smoothing frames (default: 3)\n"
        << "  --gate-hysteresis F      selection probability bonus (default: 0.02)\n"
        << "  --gate-min-score F       skip tiles below this probability (default: gate JSON min_score, else 0.8)\n"
        << "  --gate-scene-cut F       mean score jump that resets smoothing (default: 0.35)\n"
        << "  --motion-threshold F     minimum changed-pixel fraction to arm activity (default: 0.005; 0 disables)\n"
        << "  --heavy-pan-speed F      global flow magnitude in low-res px/frame that suppresses neural (default: 4.5)\n"
        << "  --heavy-pan-frames N     consecutive heavy-pan frames before suppression (default: 3)\n"
        << "  --settle-frames N        consecutive non-heavy frames before neural arm (default: 3)\n"
        << "  --activity-ms F          milliseconds an active tile stays armed after motion (default: 120; 0=off)\n"
        << "  --tile-size N            fine neural tile size in low-res px (default: 16; multiple of 8)\n"
        << "  --max-neural-area F      hard cap on neural area fraction of frame (default: 0.06)\n"
        << "  --flicker-weight F       penalise temporal HF flicker in tile ranking (default: 0; off)\n"
        << "  --detail-gain F          scale neural residual before blending (default: 1; 0..4)\n"
        << "  --neural-sharpen F       unsharp mask on neural-blended pixels (default: 0; 0..4)\n"
        << "  --debug-tiles            green=selected, yellow=active/moving, dark=static (diagnostic)\n"
        << "  --debug-csv PATH         write per-frame attention diagnostics CSV\n"
        << "  --debug-motion-csv PATH  write per-motion-tile flow/diff CSV\n"
        << "  --debug-fine-csv PATH    write per-fine-tile salience/flicker/selection CSV\n"
        << "  --sharpness N            RCAS sharpness 0..20 (default: 4; 0=max)\n"
        << "  --fullscreen             present fullscreen instead of a window\n"
        << "  --windowed               force a window (default)\n"
        << "  --vsync on|off           FIFO or immediate/mailbox (default: on)\n"
        << "  --present-timing         diagnostic display wait; reduces throughput\n"
        << "  --no-dmabuf              copy PipeWire frames through shared memory\n"
        << "  --forget-token           forget the saved portal capture permission\n"
        << "  --click-through          non-focusable overlay with no mouse input\n"
        << "  --no-click-through       keep the scaler window focusable\n"
        << "  --monitor N              present on SDL display index N (default: current)\n"
        << "  --frames N               stop after N frames (0 = until quit)\n"
        << "  --headless               render offscreen, no window\n"
        << "  --dump PATH              write the last headless frame as RGBA8\n"
        << "  --dump-input PATH        write the first source frame as RGBA8\n"
        << "  --record-input PATH      PipeWire --no-dmabuf diagnostic raw frame stream\n"
        << "  --stats N                print progress every N frames (0 = off)\n"
        << "  --gpu auto|PCI|name      Vulkan device selection\n"
        << "  --help                   show this text\n"
        << "  --version                print the version and enabled backends\n\n"
        << "Examples:\n"
        << "  " << argv0 << " --source test --windowed --frames 120\n"
        << "  " << argv0 << " --headless --frames 1 --dump frame.rgba\n"
        << "  " << argv0 << " --source pipewire --capture window \\\n"
        << "      --input 1280x720 --output 2560x1440 --fullscreen\n\n"
        << "PipeWire capture uses the desktop ScreenCast portal and requests a\n"
        << "DMA-BUF stream. It never records frames to disk unless --dump-input\n"
        << "is explicitly set.\n";
}

bool isPluginFilter(std::string_view filter)
{
    constexpr std::string_view prefix{"plugin:"};
    return filter.starts_with(prefix) &&
        openfg::plugin::validId(filter.substr(prefix.size()));
}

std::string_view nextArg(int argc, char** argv, int& index, const char* name)
{
    if (index + 1 >= argc)
        throw std::runtime_error(std::string(name) + " needs a value");
    return argv[++index];
}

vk::Extent2D parseExtent(std::string_view text)
{
    const auto position = text.find('x');
    if (position == std::string_view::npos)
        throw std::runtime_error(
            "expected a size like 1280x720, got " + std::string(text));
    const auto width = std::stoul(std::string(text.substr(0, position)));
    const auto height = std::stoul(std::string(text.substr(position + 1)));
    if (width == 0 || height == 0 || width > 16384 || height > 16384)
        throw std::runtime_error("size is out of range");
    return {
        static_cast<uint32_t>(width),
        static_cast<uint32_t>(height)
    };
}

bool parseBool(std::string_view text)
{
    if (text == "on" || text == "true" || text == "1")
        return true;
    if (text == "off" || text == "false" || text == "0")
        return false;
    throw std::runtime_error("expected on or off, got " + std::string(text));
}

Options parseOptions(int argc, char** argv, Options options)
{
    bool modelFromCli = false;
    bool gateFromCli = false;
    bool detailGainFromCli = false;
    bool neuralSharpenFromCli = false;
    for (int index = 1; index < argc; index++) {
        const std::string_view argument{argv[index]};
        if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else if (argument == "--version") {
            options.version = true;
        } else if (argument == "--source") {
            options.source = std::string(nextArg(argc, argv, index, "--source"));
        } else if (argument == "--source-file") {
            options.sourceFile = std::string(nextArg(argc, argv, index,
                "--source-file"));
        } else if (argument == "--source-timestamps") {
            options.sourceTimestamps = std::string(nextArg(argc, argv, index,
                "--source-timestamps"));
        } else if (argument == "--capture") {
            options.capture = std::string(nextArg(argc, argv, index, "--capture"));
        } else if (argument == "--input") {
            options.input = parseExtent(nextArg(argc, argv, index, "--input"));
        } else if (argument == "--output") {
            options.output = parseExtent(nextArg(argc, argv, index, "--output"));
        } else if (argument == "--crop") {
            const auto text = nextArg(argc, argv, index, "--crop");
            const auto first = text.find('x');
            const auto second = text.find('+', first == std::string_view::npos
                ? 0 : first);
            const auto third = second == std::string_view::npos
                ? std::string_view::npos : text.find('+', second + 1);
            if (first == std::string_view::npos ||
                second == std::string_view::npos ||
                third == std::string_view::npos)
                throw std::runtime_error(
                    "--crop expects WxH+X+Y, for example 1280x720+0+28");
            options.crop = vk::Rect2D{
                .offset = {
                    static_cast<int32_t>(std::stoul(std::string(
                        text.substr(second + 1, third - second - 1)))),
                    static_cast<int32_t>(std::stoul(std::string(
                        text.substr(third + 1))))
                },
                .extent = parseExtent(text.substr(0, second))
            };
            options.cropSet = true;
        } else if (argument == "--scale") {
            options.scale = static_cast<uint32_t>(
                std::stoul(std::string(nextArg(argc, argv, index, "--scale"))));
        } else if (argument == "--filter") {
            options.filter = std::string(nextArg(argc, argv, index, "--filter"));
            options.filterFromCli = true;
        } else if (argument == "--model") {
            options.model = std::string(nextArg(argc, argv, index, "--model"));
            modelFromCli = true;
        } else if (argument == "--gate") {
            options.gate = std::string(nextArg(argc, argv, index, "--gate"));
            gateFromCli = true;
        } else if (argument == "--frame-gate") {
            options.frameGate = std::string(
                nextArg(argc, argv, index, "--frame-gate"));
        } else if (argument == "--frame-gate-threshold") {
            options.frameGateThreshold = std::stof(std::string(
                nextArg(argc, argv, index, "--frame-gate-threshold")));
        } else if (argument == "--preset") {
            options.preset = std::string(nextArg(argc, argv, index, "--preset"));
        } else if (argument == "--tile-budget") {
            options.tileBudget = std::stof(
                std::string(nextArg(argc, argv, index, "--tile-budget")));
        } else if (argument == "--gate-smoothing") {
            options.gateSmoothing = static_cast<uint32_t>(std::stoul(
                std::string(nextArg(argc, argv, index, "--gate-smoothing"))));
        } else if (argument == "--gate-hysteresis") {
            options.gateHysteresis = std::stof(
                std::string(nextArg(argc, argv, index, "--gate-hysteresis")));
        } else if (argument == "--gate-min-score") {
            options.gateMinScore = std::stof(
                std::string(nextArg(argc, argv, index, "--gate-min-score")));
        } else if (argument == "--gate-scene-cut") {
            options.gateSceneCut = std::stof(
                std::string(nextArg(argc, argv, index, "--gate-scene-cut")));
        } else if (argument == "--motion-threshold") {
            options.motionThreshold = std::stof(
                std::string(nextArg(argc, argv, index,
                    "--motion-threshold")));
        } else if (argument == "--heavy-pan-speed") {
            options.heavyPanSpeed = std::stof(
                std::string(nextArg(argc, argv, index,
                    "--heavy-pan-speed")));
        } else if (argument == "--heavy-pan-frames") {
            options.heavyPanFrames = static_cast<uint32_t>(std::stoul(
                std::string(nextArg(argc, argv, index,
                    "--heavy-pan-frames"))));
        } else if (argument == "--max-neural-area") {
            options.maxNeuralArea = std::stof(
                std::string(nextArg(argc, argv, index,
                    "--max-neural-area")));
        } else if (argument == "--flicker-weight") {
            options.flickerWeight = std::stof(
                std::string(nextArg(argc, argv, index,
                    "--flicker-weight")));
        } else if (argument == "--detail-gain") {
            options.detailGain = std::stof(
                std::string(nextArg(argc, argv, index,
                    "--detail-gain")));
            detailGainFromCli = true;
        } else if (argument == "--neural-sharpen") {
            options.neuralSharpen = std::stof(
                std::string(nextArg(argc, argv, index,
                    "--neural-sharpen")));
            neuralSharpenFromCli = true;
        } else if (argument == "--settle-frames") {
            options.settleFrames = static_cast<uint32_t>(std::stoul(
                std::string(nextArg(argc, argv, index,
                    "--settle-frames"))));
        } else if (argument == "--activity-ms") {
            options.activityMs = std::stof(
                std::string(nextArg(argc, argv, index, "--activity-ms")));
        } else if (argument == "--tile-size") {
            options.tileSize = static_cast<uint32_t>(std::stoul(
                std::string(nextArg(argc, argv, index, "--tile-size"))));
        } else if (argument == "--sharpness") {
            options.sharpness = std::stof(
                std::string(nextArg(argc, argv, index, "--sharpness")));
        } else if (argument == "--frames") {
            options.frames = std::stoull(
                std::string(nextArg(argc, argv, index, "--frames")));
        } else if (argument == "--headless") {
            options.headless = true;
        } else if (argument == "--fullscreen") {
            options.fullscreen = true;
        } else if (argument == "--windowed") {
            options.fullscreen = false;
        } else if (argument == "--vsync") {
            options.vsync = parseBool(
                nextArg(argc, argv, index, "--vsync"));
        } else if (argument == "--present-timing") {
            options.presentTiming = true;
        } else if (argument == "--debug-tiles") {
            options.debugTiles = true;
        } else if (argument == "--debug-csv") {
            options.debugCsv = std::string(nextArg(argc, argv, index,
                "--debug-csv"));
        } else if (argument == "--debug-motion-csv") {
            options.debugMotionCsv = std::string(nextArg(argc, argv, index,
                "--debug-motion-csv"));
        } else if (argument == "--debug-fine-csv") {
            options.debugFineCsv = std::string(nextArg(argc, argv, index,
                "--debug-fine-csv"));
        } else if (argument == "--no-dmabuf") {
            options.useDmaBuf = false;
        } else if (argument == "--forget-token") {
            options.forgetToken = true;
        } else if (argument == "--click-through") {
            options.clickThrough = true;
        } else if (argument == "--no-click-through") {
            options.noClickThrough = true;
        } else if (argument == "--monitor") {
            const int monitor = std::stoi(std::string(
                nextArg(argc, argv, index, "--monitor")));
            if (monitor < 0)
                throw std::runtime_error("--monitor must be >= 0");
            options.monitor = monitor;
        } else if (argument == "--static") {
            options.animate = false;
        } else if (argument == "--gpu") {
            options.gpu = std::string(nextArg(argc, argv, index, "--gpu"));
        } else if (argument == "--dump") {
            options.dump = std::string(nextArg(argc, argv, index, "--dump"));
        } else if (argument == "--dump-input") {
            options.dumpInput =
                std::string(nextArg(argc, argv, index, "--dump-input"));
        } else if (argument == "--record-input") {
            options.recordInput =
                std::string(nextArg(argc, argv, index, "--record-input"));
        } else if (argument == "--stats") {
            options.stats = static_cast<uint32_t>(
                std::stoul(std::string(nextArg(argc, argv, index, "--stats"))));
        } else {
            throw std::runtime_error(
                "unknown option " + std::string(argument));
        }
    }

    const bool pluginFilter = isPluginFilter(options.filter);
    const bool neuralFilter =
        options.filter == "neural" || options.filter == "hybrid";
    if (!neuralFilter && !pluginFilter && !modelFromCli)
        options.model.clear();
    if (options.filter != "hybrid" && !pluginFilter && !gateFromCli)
        options.gate.clear();
    if (!neuralFilter && !pluginFilter) {
        if (!detailGainFromCli)
            options.detailGain = 1.0F;
        if (!neuralSharpenFromCli)
            options.neuralSharpen = 0.0F;
    }

    if (options.source != "test" && options.source != "pipewire" &&
        options.source != "file")
        throw std::runtime_error(
            "--source must be test, pipewire or file");
    if (options.source == "file" && options.sourceFile.empty())
        throw std::runtime_error("--source file needs --source-file PATH");
    if (options.capture != "monitor" && options.capture != "window")
        throw std::runtime_error(
            "--capture must be monitor or window");
    if (options.scale < 1 || options.scale > 4)
        throw std::runtime_error("--scale must be 1..4");
    if (options.output.width == 0 || options.output.height == 0)
        options.output = vk::Extent2D{
            options.input.width * options.scale,
            options.input.height * options.scale
        };
    if (options.filter != "easu" && options.filter != "easu+rcas" &&
        options.filter != "passthrough" && options.filter != "neural" &&
        options.filter != "hybrid" && !pluginFilter)
        throw std::runtime_error(
            "--filter must be easu, easu+rcas, passthrough, neural, hybrid "
            "or plugin:<id>");
    if (options.preset != "balanced" && options.preset != "quality" &&
        options.preset != "low-cost")
        throw std::runtime_error(
            "--preset must be balanced, quality or low-cost");
    if (options.tileBudget > 1.0F)
        throw std::runtime_error("--tile-budget must be 0..1");
    if (options.gateSmoothing < 1)
        throw std::runtime_error("--gate-smoothing must be at least 1");
    if (options.gateHysteresis < 0.0F)
        throw std::runtime_error("--gate-hysteresis must be non-negative");
    if (options.gateMinScore &&
        (*options.gateMinScore < 0.0F || *options.gateMinScore > 1.0F))
        throw std::runtime_error("--gate-min-score must be 0..1");
    if (options.gateSceneCut < 0.0F)
        throw std::runtime_error("--gate-scene-cut must be non-negative");
    if (!std::isfinite(options.motionThreshold) ||
        options.motionThreshold < 0.0F || options.motionThreshold > 1.0F)
        throw std::runtime_error("--motion-threshold must be 0..1");
    if (!std::isfinite(options.heavyPanSpeed) ||
        options.heavyPanSpeed < 0.0F)
        throw std::runtime_error("--heavy-pan-speed must be non-negative");
    if (options.heavyPanFrames > 1000)
        throw std::runtime_error("--heavy-pan-frames must be at most 1000");
    if (!std::isfinite(options.maxNeuralArea) ||
        options.maxNeuralArea < 0.0F || options.maxNeuralArea > 1.0F)
        throw std::runtime_error("--max-neural-area must be 0..1");
    if (options.settleFrames > 1000)
        throw std::runtime_error("--settle-frames must be at most 1000");
    if (!std::isfinite(options.activityMs) || options.activityMs < 0.0F)
        throw std::runtime_error("--activity-ms must be non-negative");
    if (!std::isfinite(options.flickerWeight) ||
        options.flickerWeight < 0.0F)
        throw std::runtime_error("--flicker-weight must be non-negative");
    if (!std::isfinite(options.detailGain) ||
        options.detailGain < 0.0F || options.detailGain > 4.0F)
        throw std::runtime_error("--detail-gain must be 0..4");
    if (!std::isfinite(options.neuralSharpen) ||
        options.neuralSharpen < 0.0F || options.neuralSharpen > 4.0F)
        throw std::runtime_error("--neural-sharpen must be 0..4");
    if (options.tileSize < 8 || options.tileSize > 256 ||
        options.tileSize % 8 != 0)
        throw std::runtime_error(
            "--tile-size must be a multiple of 8 in 8..256");
    if (options.filter == "neural" || options.filter == "hybrid") {
        if (options.model.empty())
            throw std::runtime_error(
                "--filter " + options.filter + " needs --model PATH.ofg");
        const bool integerScale = (options.output.width ==
                options.input.width * 2 &&
                options.output.height == options.input.height * 2) ||
            (options.output.width == options.input.width * 3 &&
                options.output.height == options.input.height * 3) ||
            (options.output.width == options.input.width * 4 &&
                options.output.height == options.input.height * 4);
        if (!integerScale)
            throw std::runtime_error(
                "neural/hybrid output must be input * 2, 3 or 4; "
                "use EASU/RCAS for fractional ratios such as 1080p -> 1440p");
    } else if (!options.model.empty() && !pluginFilter) {
        throw std::runtime_error(
            "--model requires --filter neural, hybrid or plugin:<id>");
    }
    if (options.filter == "hybrid") {
        if (options.gate.empty())
            throw std::runtime_error("--filter hybrid needs --gate PATH.json");
        if (options.motionThreshold == 0.0F && options.tileSize != 128)
            throw std::runtime_error(
                "--motion-threshold 0 legacy mode requires --tile-size 128");
    } else if (!pluginFilter) {
        if (options.detailGain != 1.0F || options.neuralSharpen != 0.0F)
            throw std::runtime_error(
                "--detail-gain/--neural-sharpen require --filter hybrid or "
                "plugin:<id>");
        if (!options.gate.empty())
            throw std::runtime_error(
                "--gate requires --filter hybrid or plugin:<id>");
    }
    if (!options.frameGate.empty() && options.filter != "hybrid")
        throw std::runtime_error("--frame-gate requires --filter hybrid");
    if (options.frameGateThreshold && options.frameGate.empty())
        throw std::runtime_error(
            "--frame-gate-threshold requires --frame-gate");
    if (options.frameGateThreshold &&
        (!std::isfinite(*options.frameGateThreshold) ||
         *options.frameGateThreshold < 0.0F ||
         *options.frameGateThreshold > 1.0F))
        throw std::runtime_error("--frame-gate-threshold must be 0..1");
    if (options.cropSet && options.source != "pipewire")
        throw std::runtime_error(
            "--crop requires --source pipewire");
    if (options.sharpness < 0.0F || options.sharpness > 20.0F)
        throw std::runtime_error("--sharpness must be 0..20");
    if (options.headless && options.frames == 0)
        options.frames = 1;
    if (options.presentTiming && options.headless)
        throw std::runtime_error(
            "--present-timing requires a window, not --headless");
    return options;
}

void writeFile(const std::string& path, const std::string& data)
{
    std::ofstream file{path, std::ios::binary | std::ios::trunc};
    if (!file)
        throw std::runtime_error("cannot open " + path);
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!file)
        throw std::runtime_error("cannot write " + path);
}

double percentile(std::vector<double> values, double fraction)
{
    if (values.empty())
        return 0.0;
    std::sort(values.begin(), values.end());
    const size_t index = std::min(
        values.size() - 1,
        static_cast<size_t>(fraction * static_cast<double>(values.size())));
    return values[index];
}

} // namespace

int main(int argc, char** argv)
{
    Options options;
    const auto loaded = openfg::config::load();
    if (!loaded.error.empty())
        std::cerr << "openfg-scaler: config warning: " << loaded.error << "\n";
    Options base;
    bool configNeuralDisabled = false;
    if (loaded.error.empty()) {
        const auto& scaler = loaded.config.scaler;
        base.filter = scaler.filter;
        const bool storedPluginFilter = isPluginFilter(base.filter);
        if (!scaler.neuralEnabled &&
            (base.filter == "hybrid" || base.filter == "neural" ||
                storedPluginFilter)) {
            // Neural upscaling is opt-in. A stored neural filter without the
            // explicit [scaler] neural_enabled opt-in falls back to the safe
            // EASU+RCAS baseline; an explicit CLI --filter hybrid/neural is
            // still honoured.
            configNeuralDisabled = true;
            base.filter = "easu+rcas";
        }
        base.preset = scaler.preset;
        base.tileSize = scaler.tileSize;
        base.sharpness = scaler.sharpness;
        base.detailGain = scaler.detailGain;
        base.neuralSharpen = scaler.neuralSharpen;
        base.flickerWeight = scaler.flickerWeight;
        base.maxNeuralArea = scaler.maxNeuralArea;
        base.model = scaler.model;
        base.gate = scaler.gate;
    }
    try {
        options = parseOptions(argc, argv, base);
    } catch (const std::exception& error) {
        std::cerr << "openfg-scaler: " << error.what() << "\n";
        return EXIT_FAILURE;
    }
    if (configNeuralDisabled && !options.help && !options.version &&
        !options.filterFromCli)
        std::cerr << "openfg-scaler: neural upscaling is disabled in config "
                     "([scaler] neural_enabled = false); using EASU+RCAS "
                     "(pass --filter hybrid/neural explicitly or enable the "
                     "opt-in)\n";
    if (options.help) {
        usage(argv[0]);
        return EXIT_SUCCESS;
    }
    if (options.version) {
        std::cout << "openfg-scaler 0.1.0\n"
                  << "backends: test";
#ifdef OPENFG_SCALER_HAVE_SDL3
        std::cout << ", sdl3";
#endif
#ifdef OPENFG_SCALER_HAVE_PIPEWIRE
        std::cout << ", pipewire";
#endif
        std::cout << "\n";
        return EXIT_SUCCESS;
    }

    try {
        PresentOptions presentOptions{
            .size = (options.headless || options.fullscreen)
                ? options.output
                : vk::Extent2D{1280, 720},
            .fullscreen = options.fullscreen,
            .vsync = options.vsync,
            .presentTiming = options.presentTiming,
            .headless = options.headless,
            .hidden = options.source == "pipewire",
            .clickThrough = !options.noClickThrough &&
                (options.clickThrough ||
                    (options.source == "pipewire" && options.fullscreen)),
            .monitor = options.monitor,
            .title = "OpenFG Scaler"
        };
        std::unique_ptr<Runtime> runtime;
        auto presenter = createPresenter(presentOptions);

        std::vector<const char*> instanceExtensions =
            presenter->instanceExtensions();
        std::vector<const char*> deviceExtensions;
        if (presenter->wantsSurface())
            deviceExtensions.push_back(vk::KHRSwapchainExtensionName);
        if (options.presentTiming) {
            deviceExtensions.push_back(vk::KHRPresentIdExtensionName);
            deviceExtensions.push_back(vk::KHRPresentWaitExtensionName);
        }
        if (options.source == "pipewire") {
#ifdef OPENFG_SCALER_HAVE_PIPEWIRE
            deviceExtensions.push_back(vk::EXTExternalMemoryDmaBufExtensionName);
            deviceExtensions.push_back(
                vk::EXTImageDrmFormatModifierExtensionName);
#else
            throw std::runtime_error(
                "this build has no PipeWire capture support; use --source test");
#endif
        }

        SurfaceFactory surfaceFactory;
        if (presenter->wantsSurface()) {
            surfaceFactory = [&presenter](
                vk::Instance instance, vk::SurfaceKHR& surface) {
                return presenter->createSurface(instance, surface);
            };
        }

        runtime = createRuntime(
            "openfg-scaler", instanceExtensions, deviceExtensions,
            options.gpu, surfaceFactory, options.presentTiming);
        std::string error;
        if (!presenter->init(*runtime, error))
            throw std::runtime_error(error);

        std::unique_ptr<CaptureSource> source;
        bool asyncGateCapture = false;
        if (options.source == "test") {
            source = std::make_unique<TestPatternSource>(
                *runtime, options.input, options.animate);
        } else if (options.source == "file") {
            source = std::make_unique<RawFrameSource>(
                *runtime, options.input, options.sourceFile,
                options.sourceTimestamps);
        } else {
#ifdef OPENFG_SCALER_HAVE_PIPEWIRE
            asyncGateCapture = options.filter == "hybrid" &&
                options.motionThreshold > 0.0F && runtime->asyncCompute;
            source = std::make_unique<PipeWireSource>(
                *runtime, options.input, options.capture,
                options.crop, options.cropSet, options.useDmaBuf,
                options.forgetToken, asyncGateCapture, options.recordInput);
#else
            throw std::runtime_error("PipeWire support is not built");
#endif
        }
        if (!source->start(error))
            throw std::runtime_error(error);
        presenter->show();

        std::unique_ptr<Upscaler> upscaler;
        HybridUpscaler* hybrid = nullptr;
        if (options.filter == "hybrid") {
            if (options.tileBudget < 0.0F) {
                options.tileBudget = options.preset == "quality" ? 0.50F
                    : options.preset == "low-cost" ? 0.25F : 0.40F;
            }
            HybridOptions hybridOptions;
            hybridOptions.sharpening = true;
            hybridOptions.sharpness = options.sharpness;
            hybridOptions.modelPath = options.model;
            hybridOptions.gatePath = options.gate;
            hybridOptions.frameGatePath = options.frameGate;
            hybridOptions.frameGateThreshold = options.frameGateThreshold;
            hybridOptions.selector.budget = options.tileBudget;
            hybridOptions.selector.smoothingWindow = options.gateSmoothing;
            hybridOptions.selector.hysteresis = options.gateHysteresis;
            hybridOptions.gateMinScoreOverride = options.gateMinScore;
            hybridOptions.selector.sceneCutThreshold = options.gateSceneCut;
            hybridOptions.selector.motionMin = options.motionThreshold;
            hybridOptions.heavyPanSpeed = options.heavyPanSpeed;
            hybridOptions.heavyPanFrames = options.heavyPanFrames;
            hybridOptions.settleFrames = options.settleFrames;
            hybridOptions.activityMs = options.activityMs;
            hybridOptions.tileSize = options.tileSize;
            hybridOptions.maxNeuralArea = options.maxNeuralArea;
            hybridOptions.flickerWeight = options.flickerWeight;
            hybridOptions.detailGain = options.detailGain;
            hybridOptions.neuralSharpen = options.neuralSharpen;
            hybridOptions.asyncPrepare = runtime->asyncCompute && asyncGateCapture;
            hybridOptions.debugTiles = options.debugTiles;
            hybridOptions.debugCsvPath = options.debugCsv;
            hybridOptions.debugMotionCsvPath = options.debugMotionCsv;
            hybridOptions.debugFineCsvPath = options.debugFineCsv;
            upscaler = std::make_unique<HybridUpscaler>(
                *runtime, options.input, options.output, hybridOptions);
            hybrid = static_cast<HybridUpscaler*>(upscaler.get());
        } else if (options.filter == "neural") {
            upscaler = std::make_unique<NeuralUpscaler>(
                *runtime, options.model);
        } else if (isPluginFilter(options.filter)) {
            PluginUpscalerOptions pluginOptions;
            pluginOptions.model = options.model;
            pluginOptions.gate = options.gate;
            pluginOptions.sharpness = options.sharpness;
            pluginOptions.preset = options.preset;
            pluginOptions.tileSize = options.tileSize;
            pluginOptions.maxNeuralArea = options.maxNeuralArea;
            pluginOptions.detailGain = options.detailGain;
            pluginOptions.neuralSharpen = options.neuralSharpen;
            std::string pluginError;
            upscaler = createPluginUpscaler(
                *runtime, options.filter.substr(7), pluginOptions,
                pluginError);
            if (!upscaler)
                throw std::runtime_error(pluginError);
        } else if (options.filter == "passthrough") {
            upscaler = std::make_unique<PassthroughUpscaler>();
        } else {
            upscaler = std::make_unique<EasuUpscaler>(
                *runtime, options.input, options.output,
                options.filter == "easu+rcas", options.sharpness);
        }
        const auto* neural =
            dynamic_cast<const NeuralUpscaler*>(upscaler.get());
        const bool neuralGpuTimed = neural && neural->gpuTimed();
        auto command = vkutil::createCommandBuffer(
            runtime->dld, *runtime->device, *runtime->commandPool);

        const auto queueProperties =
            runtime->physical.getQueueFamilyProperties(runtime->dld);
        const bool gpuTiming = queueProperties[runtime->queueFamily]
            .timestampValidBits != 0;
        vk::UniqueQueryPool queryPool;
        if (gpuTiming) {
            queryPool = runtime->device->createQueryPoolUnique({
                .queryType = vk::QueryType::eTimestamp,
                .queryCount = 4
            }, nullptr, runtime->dld);
        }

        std::cout << "device: " << runtime->deviceName << "\n"
                  << "source: " << source->description() << "\n"
                  << "output: " << options.output.width << "x"
                  << options.output.height << "\n"
                  << "filter: " << options.filter << "\n"
                  << "present: " << (options.headless ? "headless"
                      : options.fullscreen ? "fullscreen" : "window")
                  << "\n";

        const auto started = std::chrono::steady_clock::now();
        std::vector<double> frameTimes;
        std::vector<double> captureLatencies;
        std::vector<double> captureWaits;
        std::vector<double> acquireTimes;
        std::vector<double> submitTimes;
        std::vector<double> sourceIntervals;
        std::vector<double> neuralTimes;
        std::vector<double> hybridPrepareTimes;
        std::vector<double> hybridSelected;
        std::vector<double> hybridMoving;
        uint64_t hybridFrames = 0;
        uint64_t hybridFallbacks = 0;
        uint64_t lastSourceTimestamp = 0;
        std::vector<double> upscaleGpuTimes;
        std::vector<double> presentGpuTimes;
        uint64_t frameCount = 0;
        bool dumpedInput = false;
        const bool pipelined = source->supportsAsyncCapture() &&
            presenter->supportsDeferredWait() && !options.presentTiming;
        bool pendingGpu = false;
        uint64_t pendingTimestampNs = 0;

        const auto readGpuTimestamps = [&]() {
            if (!gpuTiming)
                return;
            std::array<uint64_t, 4> timestamps{};
            if (runtime->device->getQueryPoolResults(*queryPool, 0, 4,
                    sizeof(timestamps), timestamps.data(),
                    sizeof(uint64_t),
                    vk::QueryResultFlagBits::e64, runtime->dld) !=
                vk::Result::eSuccess)
                return;
            const double period =
                static_cast<double>(runtime->timestampPeriod);
            const double upscaleMs =
                static_cast<double>(timestamps[1] - timestamps[0]) *
                period / 1.0e6;
            upscaleGpuTimes.push_back(upscaleMs);
            if (neuralGpuTimed)
                neuralTimes.push_back(upscaleMs);
            presentGpuTimes.push_back(
                static_cast<double>(timestamps[3] - timestamps[2]) *
                period / 1.0e6);
        };
        const auto finishPendingGpu = [&]() {
            if (!pendingGpu)
                return;
            std::string waitError;
            if (!presenter->waitSubmitted(waitError))
                throw std::runtime_error(waitError);
            readGpuTimestamps();
            if (pendingTimestampNs != 0) {
                const uint64_t nowNs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
                if (nowNs > pendingTimestampNs)
                    captureLatencies.push_back(
                        static_cast<double>(nowNs - pendingTimestampNs) /
                        1.0e6);
            }
            pendingTimestampNs = 0;
            pendingGpu = false;
        };

        while (!presenter->shouldClose() &&
               (options.frames == 0 || frameCount < options.frames)) {
            presenter->pollEvents();
            const auto frameStart = std::chrono::steady_clock::now();

            Frame frame;
            if (!source->next(frame, error))
                throw std::runtime_error(error);
            const auto afterCapture = std::chrono::steady_clock::now();
            captureWaits.push_back(
                std::chrono::duration<double, std::milli>(
                    afterCapture - frameStart).count());
            if (lastSourceTimestamp != 0 &&
                frame.timestampNs > lastSourceTimestamp)
                sourceIntervals.push_back(
                    static_cast<double>(
                        frame.timestampNs - lastSourceTimestamp) / 1.0e6);
            lastSourceTimestamp = frame.timestampNs;
            // The previous frame's GPU work overlaps the wait/copy for this
            // capture. For a compute-queue gate pass, prepare can also overlap
            // it because the gate owns its buffers; otherwise complete the
            // pending frame before reusing shared upscaler resources.
            const bool overlapPrepare = hybrid &&
                hybrid->asyncPrepare();
            if (!overlapPrepare)
                finishPendingGpu();

            if (!options.dumpInput.empty() && !dumpedInput) {
                std::string data;
                if (!readbackRgba8(*runtime, frame.image, frame.extent,
                        vk::ImageLayout::eShaderReadOnlyOptimal, data, error))
                    throw std::runtime_error(error);
                writeFile(options.dumpInput, data);
                dumpedInput = true;
            }

            upscaler->resize(frame.extent, options.output);
            const auto prepareStart = std::chrono::steady_clock::now();
            if (!upscaler->prepare(*runtime, frame, error))
                throw std::runtime_error(error);
            const double prepareMs =
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - prepareStart).count();
            if (options.filter == "neural" && !neuralGpuTimed)
                neuralTimes.push_back(prepareMs);
            if (hybrid) {
                hybridPrepareTimes.push_back(prepareMs);
                hybridSelected.push_back(hybrid->selectedTiles());
                hybridMoving.push_back(hybrid->movingTiles());
                if (hybrid->hybridActive())
                    hybridFrames++;
                else
                    hybridFallbacks++;
            }

            if (overlapPrepare)
                finishPendingGpu();

            PresentTarget target;
            if (!presenter->acquire(target, error))
                throw std::runtime_error(error);
            (void)target;
            const auto afterAcquire = std::chrono::steady_clock::now();
            acquireTimes.push_back(
                std::chrono::duration<double, std::milli>(
                    afterAcquire - afterCapture).count());

            command->reset({}, runtime->dld);
            command->begin(
                { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
                runtime->dld);
            if (gpuTiming) {
                command->resetQueryPool(*queryPool, 0, 4, runtime->dld);
                command->writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe,
                    *queryPool, 0, runtime->dld);
            }
            upscaler->record(*command, frame.view, frame.extent);
            if (gpuTiming)
                command->writeTimestamp(
                    vk::PipelineStageFlagBits::eComputeShader,
                    *queryPool, 1, runtime->dld);
            if (gpuTiming)
                command->writeTimestamp(
                    vk::PipelineStageFlagBits::eComputeShader,
                    *queryPool, 2, runtime->dld);
            presenter->record(
                *runtime, *command, upscaler->view(), upscaler->outputExtent());
            if (gpuTiming)
                command->writeTimestamp(
                    vk::PipelineStageFlagBits::eBottomOfPipe,
                    *queryPool, 3, runtime->dld);
            if (!presenter->submit(
                    *command, frame.readySemaphore, frame.readyValue, error))
                throw std::runtime_error(error);
            const auto afterSubmit = std::chrono::steady_clock::now();
            submitTimes.push_back(
                std::chrono::duration<double, std::milli>(
                    afterSubmit - afterAcquire).count());
            pendingGpu = true;
            pendingTimestampNs = frame.timestampNs;
            if (!pipelined)
                finishPendingGpu();

            const auto end = std::chrono::steady_clock::now();
            frameTimes.push_back(
                std::chrono::duration<double, std::milli>(end - frameStart)
                    .count());
            frameCount++;

            if (options.stats != 0 && frameCount % options.stats == 0) {
                const double elapsed =
                    std::chrono::duration<double>(end - started).count();
                std::cerr << "frames: " << frameCount
                          << "  fps: " << static_cast<double>(frameCount) /
                              std::max(0.001, elapsed)
                          << "  cpu: " << frameTimes.back() << " ms\n";
            }
        }

        finishPendingGpu();
        source->stop();
        const auto ended = std::chrono::steady_clock::now();
        const double elapsed =
            std::chrono::duration<double>(ended - started).count();
        std::cout << "frames: " << frameCount << "\n"
                  << "time: " << elapsed << " s\n"
                  << "fps: " << static_cast<double>(frameCount) /
                      std::max(0.001, elapsed) << "\n";
        if (!frameTimes.empty()) {
            const double total = std::accumulate(
                frameTimes.begin(), frameTimes.end(), 0.0);
            std::cout << "cpu: " << total /
                    static_cast<double>(frameTimes.size())
                      << " ms avg, " << percentile(frameTimes, 0.50)
                      << " p50, " << percentile(frameTimes, 0.95)
                      << " p95\n";
        }
        if (!neuralTimes.empty()) {
            const double total = std::accumulate(
                neuralTimes.begin(), neuralTimes.end(), 0.0);
            std::cout << "neural: " << total /
                    static_cast<double>(neuralTimes.size())
                      << " ms avg, " << percentile(neuralTimes, 0.50)
                      << " p50, " << percentile(neuralTimes, 0.95)
                      << " p95 "
                      << (neuralGpuTimed
                          ? "(Vulkan compute)"
                          : "(readback + ncnn + upload)")
                      << "\n";
        }
        if (!captureWaits.empty()) {
            std::cout << "capture wait: "
                      << percentile(captureWaits, 0.50) << " p50, "
                      << percentile(captureWaits, 0.95) << " p95; "
                      << "acquire: " << percentile(acquireTimes, 0.50)
                      << " p50, " << percentile(acquireTimes, 0.95)
                      << " p95; submit: " << percentile(submitTimes, 0.50)
                      << " p50, " << percentile(submitTimes, 0.95)
                      << " p95\n";
            if (!sourceIntervals.empty())
                std::cout << "source interval: "
                          << percentile(sourceIntervals, 0.50) << " p50, "
                          << percentile(sourceIntervals, 0.95) << " p95\n";
        }
        if (!captureLatencies.empty()) {
            const double total = std::accumulate(
                captureLatencies.begin(), captureLatencies.end(), 0.0);
            std::cout << (options.presentTiming
                    ? "capture to display: "
                    : "capture to present: ")
                      << total / static_cast<double>(captureLatencies.size())
                      << " ms avg, " << percentile(captureLatencies, 0.50)
                      << " p50, " << percentile(captureLatencies, 0.95)
                      << " p95\n";
        }
        if (hybrid) {
            if (!hybridPrepareTimes.empty()) {
                const double total = std::accumulate(
                    hybridPrepareTimes.begin(), hybridPrepareTimes.end(), 0.0);
                std::cout << "hybrid prepare: " << total /
                        static_cast<double>(hybridPrepareTimes.size())
                          << " ms avg, "
                          << percentile(hybridPrepareTimes, 0.50)
                          << " p50, " << percentile(hybridPrepareTimes, 0.95)
                          << " p95 (EASU + gate + selection)\n";
            }
            if (!hybridSelected.empty()) {
                const double total = std::accumulate(
                    hybridSelected.begin(), hybridSelected.end(), 0.0);
                std::cout << "hybrid: " << hybridFrames << " neural frame(s), "
                          << hybridFallbacks << " fallback(s), "
                          << total / static_cast<double>(hybridSelected.size())
                          << " tile(s) selected avg"
                          << " of " << hybrid->tileCount() << "\n";
            }
            if (!hybridMoving.empty()) {
                const double total = std::accumulate(
                    hybridMoving.begin(), hybridMoving.end(), 0.0);
                std::cout << "hybrid motion: "
                          << total / static_cast<double>(hybridMoving.size())
                          << " active/moving tile(s) avg of "
                          << hybrid->tileCount() << "\n";
            }
        }
        if (!upscaleGpuTimes.empty()) {
            const double upscale = std::accumulate(
                upscaleGpuTimes.begin(), upscaleGpuTimes.end(), 0.0) /
                static_cast<double>(upscaleGpuTimes.size());
            const double present = std::accumulate(
                presentGpuTimes.begin(), presentGpuTimes.end(), 0.0) /
                static_cast<double>(presentGpuTimes.size());
            std::cout << "gpu upscale: " << upscale << " ms avg, "
                      << percentile(upscaleGpuTimes, 0.50) << " p50, "
                      << percentile(upscaleGpuTimes, 0.95) << " p95\n"
                      << "gpu present: " << present << " ms avg, "
                      << percentile(presentGpuTimes, 0.50) << " p50, "
                      << percentile(presentGpuTimes, 0.95) << " p95\n";
        }

        if (!options.dump.empty()) {
            if (!presenter->saveFrame(options.dump, error))
                throw std::runtime_error(error);
            std::cout << "wrote " << options.dump << "\n";
        }

        upscaler.reset();
        source.reset();
        queryPool.reset();
        command.reset();
        presenter.reset();
        runtime.reset();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "openfg-scaler: " << error.what() << "\n";
        return EXIT_FAILURE;
    }
}
