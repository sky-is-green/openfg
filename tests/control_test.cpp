/* SPDX-License-Identifier: MIT */

#include "control/control.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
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

}

int main() {
    using namespace openfg::control;

    State state;
    std::string error;
    expect(parse("pid = 42\nattached = true\noverlay = true\npaused = off\n"
                 "benchmark = true\n"
                 "multiplier = 3\nfill_fps = 165\ntarget_fps = 60\n"
                 "max_presented_fps = -1\n"
                 "overlay_position = top-right\noverlay_margin = 12\n"
                 "overlay_opacity = 70\noverlay_size = 2\n"
                 "overlay_font = compact\noverlay_detail = detailed\n"
                 "overlay_theme = mine\noverlay_single_line = true\n"
                 "overlay_items = fps,p99,low1,low01,graph\n"
                 "unknown_key = 7\n",
                 state, error),
        "control sample parses");
    expect(state.pid == 42, "pid parsed");
    expect(state.attached && *state.attached, "attached parsed");
    expect(state.overlay && *state.overlay, "overlay parsed");
    expect(state.paused && !*state.paused, "paused parsed");
    expect(state.benchmark && *state.benchmark, "benchmark parsed");
    expect(state.multiplier && *state.multiplier == 3, "multiplier parsed");
    expect(state.fillFps && *state.fillFps == 165, "fill_fps parsed");
    expect(state.targetFps && *state.targetFps == 60, "target_fps parsed");
    expect(state.maxPresentedFps && *state.maxPresentedFps == -1,
        "max_presented_fps parsed");
    expect(state.overlayPosition && *state.overlayPosition == "top-right",
        "overlay_position parsed");
    expect(state.overlayMargin && *state.overlayMargin == 12 &&
        state.overlayOpacity && *state.overlayOpacity == 70 &&
        state.overlaySize && *state.overlaySize == 2,
        "overlay layout numbers parsed");
    expect(state.overlayFont && *state.overlayFont == "compact" &&
        state.overlayDetail && *state.overlayDetail == "detailed",
        "overlay font and detail parsed");
    expect(state.overlayTheme && *state.overlayTheme == "mine" &&
        state.overlaySingleLine && *state.overlaySingleLine,
        "overlay theme and single-line parsed");
    expect(state.overlayItems && state.overlayItems->size() == 5 &&
        state.overlayItems->at(1) == "p99" &&
        state.overlayItems->at(4) == "graph",
        "overlay items parsed");

    const std::string text = serialize(state);
    State roundTrip;
    error.clear();
    expect(parse(text, roundTrip, error), "serialized state parses");
    expect(roundTrip.pid == state.pid && roundTrip.attached == state.attached &&
        roundTrip.overlay == state.overlay &&
        roundTrip.paused == state.paused &&
        roundTrip.benchmark == state.benchmark &&
        roundTrip.multiplier == state.multiplier &&
        roundTrip.fillFps == state.fillFps &&
        roundTrip.targetFps == state.targetFps &&
        roundTrip.maxPresentedFps == state.maxPresentedFps &&
        roundTrip.overlayPosition == state.overlayPosition &&
        roundTrip.overlayMargin == state.overlayMargin &&
        roundTrip.overlayOpacity == state.overlayOpacity &&
        roundTrip.overlaySize == state.overlaySize &&
        roundTrip.overlayFont == state.overlayFont &&
        roundTrip.overlayDetail == state.overlayDetail &&
        roundTrip.overlayTheme == state.overlayTheme &&
        roundTrip.overlaySingleLine == state.overlaySingleLine &&
        roundTrip.overlayItems == state.overlayItems,
        "round trip keeps every override");

    expect(!parse("multiplier = 5\n", state, error), "bad multiplier rejected");
    expect(!parse("overlay = maybe\n", state, error), "bad bool rejected");
    expect(!parse("fill_fps = -2\n", state, error), "out-of-range fill rejected");
    State autoFill;
    expect(parse("fill_fps = -1\n", autoFill, error) && autoFill.fillFps &&
        *autoFill.fillFps == -1, "auto display-refresh fill parsed");
    expect(!parse("max_presented_fps = 5\n", state, error),
        "out of range presented cap rejected");
    expect(!parse("overlay_position = nowhere\n", state, error),
        "invalid overlay position rejected");
    expect(!parse("overlay_items = fps,unknown\n", state, error),
        "invalid overlay item rejected");
    expect(!parse("overlay_theme = \n", state, error),
        "empty overlay theme rejected");

    const auto directory = std::filesystem::temp_directory_path() /
        ("openfg-control-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(directory);
    const auto path = directory / "openfg" / "control";
    setenv("XDG_STATE_HOME", directory.c_str(), 1);
    unsetenv("OPENFG_CONTROL");
    expect(defaultPath() == path, "default path uses the state dir");

    State missing;
    error.clear();
    expect(!load(path, missing, &error) && error.empty(),
        "missing control file is not an error");

    State written;
    written.pid = 99;
    written.overlay = true;
    written.paused = false;
    expect(store(path, written, &error), "control file stores");
    State loaded;
    error.clear();
    expect(load(path, loaded, &error), "control file loads");
    expect(loaded.pid == 99 && loaded.overlay && *loaded.overlay &&
        loaded.paused && !*loaded.paused, "stored overrides match");
    expect(clear(path, &error), "control file clears");
    expect(!std::filesystem::exists(path), "control file removed");

    std::filesystem::remove_all(directory);
    if (failures == 0)
        std::printf("control checks passed\n");
    return failures == 0 ? 0 : 1;
}
