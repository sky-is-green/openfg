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
                 "multiplier = 3\nfill_fps = 165\ntarget_fps = 60\n"
                 "max_presented_fps = -1\nunknown_key = 7\n",
                 state, error),
        "control sample parses");
    expect(state.pid == 42, "pid parsed");
    expect(state.attached && *state.attached, "attached parsed");
    expect(state.overlay && *state.overlay, "overlay parsed");
    expect(state.paused && !*state.paused, "paused parsed");
    expect(state.multiplier && *state.multiplier == 3, "multiplier parsed");
    expect(state.fillFps && *state.fillFps == 165, "fill_fps parsed");
    expect(state.targetFps && *state.targetFps == 60, "target_fps parsed");
    expect(state.maxPresentedFps && *state.maxPresentedFps == -1,
        "max_presented_fps parsed");

    const std::string text = serialize(state);
    State roundTrip;
    error.clear();
    expect(parse(text, roundTrip, error), "serialized state parses");
    expect(roundTrip.pid == state.pid && roundTrip.attached == state.attached &&
        roundTrip.overlay == state.overlay &&
        roundTrip.paused == state.paused &&
        roundTrip.multiplier == state.multiplier &&
        roundTrip.fillFps == state.fillFps &&
        roundTrip.targetFps == state.targetFps &&
        roundTrip.maxPresentedFps == state.maxPresentedFps,
        "round trip keeps every override");

    expect(!parse("multiplier = 5\n", state, error), "bad multiplier rejected");
    expect(!parse("overlay = maybe\n", state, error), "bad bool rejected");
    expect(!parse("fill_fps = -1\n", state, error), "negative fill rejected");
    expect(!parse("max_presented_fps = 5\n", state, error),
        "out of range presented cap rejected");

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
