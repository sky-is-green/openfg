/* SPDX-License-Identifier: MIT */

// Small dependency-free checks for the config parser and the [video] profile.

#include "config/config.hpp"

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

    constexpr const char* CONFIG = R"(
[openfg]
enabled = true
gpu = "auto"
cross_gpu = false
multiplier = 2
fill_fps = 165
overlay = true
extra_swapchain_images = "auto"
present_mode = "mailbox"
min_source_fps = 20
latency_governor = true
target_fps = 120
max_presented_fps = -1
performance_mode = false
generator = "blend"
pacing = "capped"
present_timing = true
benchmark = true
benchmark_path = "/tmp/openfg-bench/run1"
debug = false

[overlay]
position = "top-right"
margin = 12
opacity = 75
size = 2
font = "compact"
detail = "detailed"
theme = "custom"
single_line = true
items = ["fps", "frametime", "overhead"]

[video]
processes = ["customplayer.exe"]
multiplier = 4
target_fps = 0
performance_mode = false
safe = true

[scaler]
backend = "gamescope"
neural_enabled = true
filter = "hybrid"
preset = "quality"
tile_size = 16
sharpness = 2.5
detail_gain = 1.25
neural_sharpen = 0.5
flicker_weight = 8
max_neural_area = 0.08
model = "/models/v6/model.ofg"
gate = "/models/v6/gate.json"

[hotkeys]
toggle_overlay = "Meta+Shift+O"
pause_generation = ""
toggle_osd = "Meta+Shift+F"
)";

}

int main() {
    using namespace openfg::config;

    const auto parsed = parse(CONFIG, "config-test.toml");
    expect(parsed.error.empty(), "the sample config parses");
    if (!parsed.error.empty())
        return 1;

    expect(parsed.config.video.processes.size() == 1, "video processes parsed");
    expect(parsed.config.video.processes.front() == "customplayer.exe",
        "extra video player name parsed");
    expect(parsed.config.video.multiplier == 4, "video multiplier parsed");
    expect(parsed.config.video.safe, "video safe parsed");
    expect(parsed.config.multiplier == 2, "global multiplier stays separate");
    expect(parsed.config.generator == "blend", "generator parsed");
    expect(parsed.config.scaler.backend == "gamescope",
        "scaler backend parsed");
    expect(parsed.config.pacing == "capped", "pacing parsed");
    expect(parsed.config.presentTiming, "present timing parsed");
    expect(parsed.config.benchmark, "benchmark parsed");
    expect(parsed.config.benchmarkPath == "/tmp/openfg-bench/run1",
        "benchmark path parsed");
    expect(parsed.config.fillFps == 165.0, "fill_fps parsed");
    expect(parsed.config.overlay, "overlay parsed");
    expect(parsed.config.extraSwapchainImages == "auto",
        "extra swapchain image mode parsed");
    expect(parsed.config.presentMode == "mailbox",
        "present mode policy parsed");
    expect(parsed.config.minSourceFps == 20,
        "minimum source fps floor parsed");
    expect(parsed.config.latencyGovernor,
        "latency governor parsed");
    expect(parsed.config.hotkeys.toggleOverlay == "Meta+Shift+O",
        "overlay hotkey parsed");
    expect(parsed.config.hotkeys.pauseGeneration.empty(),
        "empty hotkey disables the binding");
    expect(parsed.config.hotkeys.toggleOsd == "Meta+Shift+F",
        "OSD hotkey parsed");
    expect(parsed.config.overlayOptions.position == "top-right",
        "overlay position parsed");
    expect(parsed.config.overlayOptions.margin == 12,
        "overlay margin parsed");
    expect(parsed.config.overlayOptions.opacity == 75,
        "overlay opacity parsed");
    expect(parsed.config.overlayOptions.size == 2,
        "overlay size parsed");
    expect(parsed.config.overlayOptions.font == "compact",
        "overlay font parsed");
    expect(parsed.config.overlayOptions.detail == "detailed",
        "overlay detail parsed");
    expect(parsed.config.overlayOptions.theme == "custom" &&
        parsed.config.overlayOptions.singleLine,
        "overlay theme and single-line parsed");
    expect(parsed.config.overlayOptions.items.size() == 3 &&
        parsed.config.overlayOptions.items[1] == "frametime",
        "overlay items parsed");
    expect(parsed.config.scaler.neuralEnabled,
        "scaler neural opt-in parsed");
    expect(parsed.config.scaler.filter == "hybrid", "scaler filter parsed");
    expect(parsed.config.scaler.preset == "quality", "scaler preset parsed");
    expect(parsed.config.scaler.tileSize == 16, "scaler tile size parsed");
    expect(parsed.config.scaler.sharpness == 2.5F, "scaler sharpness parsed");
    expect(parsed.config.scaler.detailGain == 1.25F, "scaler detail gain parsed");
    expect(parsed.config.scaler.neuralSharpen == 0.5F, "scaler neural sharpen parsed");
    expect(parsed.config.scaler.flickerWeight == 8.0F, "scaler flicker weight parsed");
    expect(parsed.config.scaler.maxNeuralArea == 0.08F, "scaler max area parsed");
    expect(parsed.config.scaler.model == "/models/v6/model.ofg", "scaler model parsed");
    expect(parsed.config.scaler.gate == "/models/v6/gate.json", "scaler gate parsed");
    const auto newItems = parse(
        "[overlay]\ntheme = \"mine\"\nsingle_line = true\n"
        "items = [\"p50\", \"p95\", \"p99\", \"jitter\", \"ratio\", "
        "\"low1\", \"low01\", \"graph\"]\n",
        "new-overlay-items.toml");
    expect(newItems.error.empty() &&
        newItems.config.overlayOptions.items.size() == 8 &&
        newItems.config.overlayOptions.items[4] == "ratio" &&
        newItems.config.overlayOptions.items[7] == "graph",
        "rich telemetry and graph overlay items parse");

    std::string ffxConfig{CONFIG};
    const auto ffxPosition = ffxConfig.find("generator = \"blend\"");
    ffxConfig.replace(ffxPosition,
        std::string("generator = \"blend\"").size(), "generator = \"ffx\"");
    const auto ffx = parse(ffxConfig, "ffx.toml");
    expect(ffx.error.empty(), "the FidelityFX generator is accepted");
    expect(ffx.config.generator == "ffx", "FidelityFX generator parsed");

    const auto defaults = parse("[openfg]\nenabled = true\n", "defaults.toml");
    expect(defaults.error.empty(), "minimal config parses");
    expect(!defaults.config.scaler.neuralEnabled &&
        defaults.config.scaler.filter == "easu+rcas",
        "neural upscaling defaults to opt-out baseline");
    expect(defaults.config.pacing == "adaptive",
        "pacing defaults to adaptive");
    const auto autoFill = parse("[openfg]\nenabled = true\nfill_fps = -1\n",
        "auto-fill.toml");
    expect(autoFill.error.empty() && autoFill.config.fillFps == -1.0,
        "fill_fps = -1 resolves to the display refresh later");
    expect(parse(toToml(autoFill.config), "auto-fill-roundtrip.toml").config
        .fillFps == -1.0, "round-trip keeps fill_fps = -1");
    expect(defaults.config.generator == "ffx",
        "generator defaults to ffx");
    expect(defaults.config.overlayOptions.position == "bottom-left" &&
        defaults.config.overlayOptions.opacity == 90 &&
        defaults.config.overlayOptions.items.size() == 3,
        "overlay defaults are present");
    expect(parsed.config.maxPresentedFps == -1, "max presented fps parsed");

    const auto video = withVideoProfile(parsed.config, { "mpv" });
    expect(isVideoPlayer("mpv"), "built-in video player detected");
    expect(isVideoPlayer("C:\\Program Files\\VideoLAN\\VLC\\vlc.exe"),
        "Windows video player basename detected");
    expect(!isVideoPlayer("Spyro-Win64-Shipping.exe"),
        "games are not video players");
    expect(video.multiplier == 4, "video profile overrides the multiplier");
    expect(video.targetFps == 0, "video profile overrides target_fps");
    expect(video.videoSafe, "video profile enables safe mode");

    const auto customVideo = withVideoProfile(parsed.config, { "customplayer.exe" });
    expect(customVideo.multiplier == 4,
        "extra video.processes player gets the video profile");

    const auto game = withVideoProfile(parsed.config, { "game.exe" });
    expect(game.multiplier == 2, "games keep the global multiplier");
    expect(!game.videoSafe, "games do not get the cut guard");

    expect(matchesVideoProfile(parsed.config, { "mpv" }),
        "built-in player matches the video profile");
    expect(!matchesVideoProfile(parsed.config, { "Spyro-Win64-Shipping.exe" }),
        "unlisted game has no video profile");

    const auto legacy = parse(
        "[openfg]\nenabled = true\n"
        "[processes]\ninclude = [\"old.exe\"]\nexclude = [\"blocked.exe\"]\n",
        "legacy.toml");
    expect(legacy.error.empty(), "legacy [processes] section is accepted");
    expect(toToml(legacy.config).find("[processes]") == std::string::npos,
        "toToml no longer emits the removed application filter");

    const auto gamesDirectory = std::filesystem::temp_directory_path() /
        ("openfg-games-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(gamesDirectory);
    std::filesystem::create_directories(gamesDirectory / "openfg");
    {
        std::ofstream games{gamesDirectory / "openfg" / "games.json"};
        games << R"({"version": 1, "games": [{"process": "Spyro-Win64-Shipping.exe",
            "title": "process", "path": "", "last_used": 1}]})";
    }
    const char* oldXdg = std::getenv("XDG_CONFIG_HOME");
    const std::string savedXdg = oldXdg ? oldXdg : "";
    setenv("XDG_CONFIG_HOME", gamesDirectory.c_str(), 1);
    expect(savedGameMatches({ "Spyro-Win64-Shipping.exe" }),
        "saved games list matches a stored process");
    expect(!savedGameMatches({ "other.exe" }),
        "saved games list rejects an unknown process");
    if (oldXdg)
        setenv("XDG_CONFIG_HOME", savedXdg.c_str(), 1);
    else
        unsetenv("XDG_CONFIG_HOME");
    std::filesystem::remove_all(gamesDirectory);

    const auto roundTrip = parse(toToml(video), "round-trip.toml");
    expect(roundTrip.error.empty(), "toToml output parses");
    expect(roundTrip.config.video.multiplier == 4, "round-trip keeps the video multiplier");
    expect(roundTrip.config.video.safe, "round-trip keeps the cut guard");
    expect(roundTrip.config.maxPresentedFps == -1,
        "round-trip keeps the presented-frame cap");
    expect(roundTrip.config.pacing == "capped",
        "round-trip keeps the pacing mode");
    expect(roundTrip.config.benchmark &&
        roundTrip.config.benchmarkPath == "/tmp/openfg-bench/run1",
        "round-trip keeps benchmark mode and path");
    expect(roundTrip.config.fillFps == 165.0,
        "round-trip keeps fill_fps");
    expect(roundTrip.config.overlay, "round-trip keeps overlay");
    expect(roundTrip.config.extraSwapchainImages == "auto",
        "round-trip keeps extra swapchain image mode");
    expect(roundTrip.config.presentMode == "mailbox",
        "round-trip keeps present mode policy");
    expect(roundTrip.config.minSourceFps == 20 &&
        roundTrip.config.latencyGovernor,
        "round-trip keeps source floor and latency governor");
    expect(roundTrip.config.hotkeys.toggleOverlay == "Meta+Shift+O",
        "round-trip keeps the overlay hotkey");
    expect(roundTrip.config.hotkeys.pauseGeneration.empty(),
        "round-trip keeps a disabled hotkey");
    expect(roundTrip.config.overlayOptions.position == "top-right" &&
        roundTrip.config.overlayOptions.opacity == 75 &&
        roundTrip.config.overlayOptions.font == "compact" &&
        roundTrip.config.overlayOptions.theme == "custom" &&
        roundTrip.config.overlayOptions.singleLine &&
        roundTrip.config.overlayOptions.items.size() == 3,
        "round-trip keeps overlay customization");
    expect(roundTrip.config.scaler.neuralEnabled &&
        roundTrip.config.scaler.filter == "hybrid" &&
        roundTrip.config.scaler.preset == "quality" &&
        roundTrip.config.scaler.sharpness == 2.5F &&
        roundTrip.config.scaler.detailGain == 1.25F &&
        roundTrip.config.scaler.neuralSharpen == 0.5F &&
        roundTrip.config.scaler.maxNeuralArea == 0.08F,
        "round-trip keeps scaler tuning");

    std::string badOverlay{CONFIG};
    const auto opacityPosition = badOverlay.find("opacity = 75");
    badOverlay.replace(opacityPosition, std::string("opacity = 75").size(),
        "opacity = 150");
    expect(!parse(badOverlay, "bad-overlay.toml").error.empty(),
        "an out-of-range overlay opacity is rejected");

    std::string emptyOverlay{CONFIG};
    const auto itemsPosition =
        emptyOverlay.find("items = [\"fps\", \"frametime\", \"overhead\"]");
    emptyOverlay.replace(itemsPosition,
        std::string("items = [\"fps\", \"frametime\", \"overhead\"]").size(),
        "items = []");
    expect(!parse(emptyOverlay, "empty-overlay.toml").error.empty(),
        "an empty overlay item list is rejected");

    std::string badFill{CONFIG};
    const auto fillPosition = badFill.find("fill_fps = 165");
    badFill.replace(fillPosition, std::string("fill_fps = 165").size(),
        "fill_fps = 2000");
    expect(!parse(badFill, "bad-fill.toml").error.empty(),
        "an out-of-range fill_fps is rejected");

    std::string negFill{CONFIG};
    const auto negFillPosition = negFill.find("fill_fps = 165");
    negFill.replace(negFillPosition, std::string("fill_fps = 165").size(),
        "fill_fps = -2");
    expect(!parse(negFill, "neg-fill.toml").error.empty(),
        "fill_fps below -1 is rejected");

    std::string badImages{CONFIG};
    const auto imagesPosition =
        badImages.find("extra_swapchain_images = \"auto\"");
    badImages.replace(imagesPosition,
        std::string("extra_swapchain_images = \"auto\"").size(),
        "extra_swapchain_images = \"sometimes\"");
    expect(!parse(badImages, "bad-images.toml").error.empty(),
        "an invalid swapchain image mode is rejected");

    std::string badPresentMode{CONFIG};
    const auto presentModePosition = badPresentMode.find("present_mode = \"mailbox\"");
    badPresentMode.replace(presentModePosition,
        std::string("present_mode = \"mailbox\"").size(),
        "present_mode = \"immediate\"");
    expect(!parse(badPresentMode, "bad-present-mode.toml").error.empty(),
        "an invalid present mode policy is rejected");

    std::string badFloor{CONFIG};
    const auto floorPosition = badFloor.find("min_source_fps = 20");
    badFloor.replace(floorPosition, std::string("min_source_fps = 20").size(),
        "min_source_fps = 500");
    expect(!parse(badFloor, "bad-floor.toml").error.empty(),
        "an out-of-range minimum source fps is rejected");

    std::string badPacing{CONFIG};
    const auto pacingPosition = badPacing.find("pacing = \"capped\"");
    badPacing.replace(pacingPosition,
        std::string("pacing = \"capped\"").size(), "pacing = \"nope\"");
    expect(!parse(badPacing, "bad-pacing.toml").error.empty(),
        "an invalid pacing mode is rejected");

    std::string badCap{CONFIG};
    const auto capPosition = badCap.find("max_presented_fps = -1");
    badCap.replace(capPosition, std::string("max_presented_fps = -1").size(),
        "max_presented_fps = 5");
    expect(!parse(badCap, "bad-cap.toml").error.empty(),
        "an out-of-range presented cap is rejected");

    std::string brokenGenerator{CONFIG};
    const auto generatorPosition = brokenGenerator.find("generator = \"blend\"");
    brokenGenerator.replace(generatorPosition,
        std::string("generator = \"blend\"").size(), "generator = \"nope\"");
    expect(!parse(brokenGenerator, "bad-generator.toml").error.empty(),
        "an invalid generator is rejected");

    std::string badScaler{CONFIG};
    const auto scalerPosition = badScaler.find("detail_gain = 1.25");
    badScaler.replace(scalerPosition, std::string("detail_gain = 1.25").size(),
        "detail_gain = 9.0");
    expect(!parse(badScaler, "bad-scaler.toml").error.empty(),
        "an out-of-range scaler detail gain is rejected");

    std::string badBackend{CONFIG};
    const auto backendPosition = badBackend.find("backend = \"gamescope\"");
    badBackend.replace(backendPosition,
        std::string("backend = \"gamescope\"").size(),
        "backend = \"other\"");
    expect(!parse(badBackend, "bad-backend.toml").error.empty(),
        "an invalid scaler backend is rejected");

    std::string missingModel{CONFIG};
    const auto modelPosition = missingModel.find(
        "model = \"/models/v6/model.ofg\"");
    missingModel.replace(modelPosition,
        std::string("model = \"/models/v6/model.ofg\"").size(),
        "model = \"\"");
    expect(!parse(missingModel, "missing-model.toml").error.empty(),
        "neural opt-in without a model is rejected");

    std::string broken{CONFIG};
    const auto position = broken.find("multiplier = 4");
    broken.replace(position, std::string("multiplier = 4").size(), "multiplier = 5");
    const auto invalid = parse(broken, "invalid.toml");
    expect(!invalid.error.empty(), "an invalid video multiplier is rejected");

    const auto reloadPath = std::filesystem::temp_directory_path() /
        ("openfg-reload-test-" + std::to_string(::getpid()) + ".toml");
    {
        std::ofstream file{reloadPath};
        file << "[openfg]\nenabled = true\ntarget_fps = 120\n";
    }
    setenv("OPENFG_CONFIG", reloadPath.c_str(), 1);
    const auto firstReload = reloadProcessConfig();
    expect(firstReload.error.empty() && firstReload.config.targetFps == 120,
        "reloadProcessConfig reads the current config");
    {
        std::ofstream file{reloadPath};
        file << "[openfg]\nenabled = true\ntarget_fps = 0\nfill_fps = 0\n";
    }
    const auto secondReload = reloadProcessConfig();
    expect(secondReload.error.empty() && secondReload.config.targetFps == 0 &&
        secondReload.config.fillFps == 0.0,
        "reloadProcessConfig sees a saved gate-off update");
    unsetenv("OPENFG_CONFIG");
    std::filesystem::remove(reloadPath);

    const auto names = processNames();
    if (!names.empty()) {
        const auto directory = std::filesystem::temp_directory_path() /
            ("openfg-profile-test-" + std::to_string(::getpid()));
        std::filesystem::create_directories(directory);
        const auto profilePath = directory / (names.front() + ".toml");
        {
            std::ofstream profile{profilePath};
            profile << "[openfg]\nenabled = true\nmax_presented_fps = 60\n";
        }
        unsetenv("OPENFG_CONFIG");
        setenv("OPENFG_PROFILE_DIR", directory.c_str(), 1);
        expect(profilePathFor({names.front()}) == profilePath,
            "profilePathFor finds the matching profile");
        expect(profilePathFor({"not-a-profile.exe"}).empty(),
            "profilePathFor returns empty when no profile matches");
        const auto& profile = processConfig();
        expect(profile.path == profilePath, "per-game profile path selected");
        expect(profile.config.maxPresentedFps == 60,
            "per-game profile config loaded");
        std::filesystem::remove_all(directory);
        unsetenv("OPENFG_PROFILE_DIR");
    }

    if (failures == 0)
        std::printf("config checks passed\n");
    return failures == 0 ? 0 : 1;
}
