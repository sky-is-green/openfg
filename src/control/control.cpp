/* SPDX-License-Identifier: MIT */

#include "control.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace openfg::control {
namespace {

    std::string trim(std::string_view text) {
        while (!text.empty() &&
               std::isspace(static_cast<unsigned char>(text.front())))
            text.remove_prefix(1);
        while (!text.empty() &&
               std::isspace(static_cast<unsigned char>(text.back())))
            text.remove_suffix(1);
        return std::string(text);
    }

    std::string lower(std::string text) {
        std::transform(text.begin(), text.end(), text.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    }

    bool parseBool(const std::string& text, bool& value) {
        const std::string v = lower(trim(text));
        if (v == "true" || v == "1" || v == "on" || v == "yes") {
            value = true;
            return true;
        }
        if (v == "false" || v == "0" || v == "off" || v == "no") {
            value = false;
            return true;
        }
        return false;
    }

    bool parseInteger(const std::string& text, long long& value) {
        const std::string v = trim(text);
        if (v.empty())
            return false;
        errno = 0;
        char* end{};
        const long long parsed = std::strtoll(v.c_str(), &end, 10);
        if (errno || !end || *end != '\0')
            return false;
        value = parsed;
        return true;
    }

    bool fail(std::string& error, const std::string& message) {
        error = message;
        return false;
    }

}

bool State::empty() const {
    return pid == 0 && !attached && !overlay && !paused && !multiplier &&
        !fillFps && !targetFps && !maxPresentedFps;
}

std::filesystem::path defaultPath() {
    if (const char* overridePath = std::getenv("OPENFG_CONTROL");
        overridePath && *overridePath)
        return overridePath;
    // State directory, not XDG_RUNTIME_DIR: Steam/Proton containers have a
    // private runtime directory, so the host OSD/tray/CLI could not share it.
    if (const char* state = std::getenv("XDG_STATE_HOME"); state && *state)
        return std::filesystem::path(state) / "openfg" / "control";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".local" / "state" / "openfg" /
            "control";
    return "/tmp/openfg-control";
}

bool parse(const std::string& text, State& state, std::string& error) {
    State parsed;
    std::istringstream stream(text);
    std::string raw;
    unsigned lineNumber{0};
    while (std::getline(stream, raw)) {
        lineNumber++;
        if (!raw.empty() && raw.back() == '\r')
            raw.pop_back();
        const size_t comment = raw.find('#');
        if (comment != std::string::npos)
            raw.erase(comment);
        const std::string line = trim(raw);
        if (line.empty())
            continue;
        const size_t equals = line.find('=');
        if (equals == std::string::npos)
            return fail(error, "line " + std::to_string(lineNumber) +
                ": expected key = value");
        const std::string key = trim(std::string_view(line).substr(0, equals));
        const std::string valueText =
            trim(std::string_view(line).substr(equals + 1));
        if (key.empty())
            return fail(error, "line " + std::to_string(lineNumber) +
                ": empty key");

        if (key == "pid") {
            long long value{};
            if (!parseInteger(valueText, value) || value < 0 ||
                value > 4294967295LL)
                return fail(error, "line " + std::to_string(lineNumber) +
                    ": invalid pid");
            parsed.pid = static_cast<unsigned>(value);
        } else if (key == "overlay" || key == "paused" ||
                   key == "attached") {
            bool value{};
            if (!parseBool(valueText, value))
                return fail(error, "line " + std::to_string(lineNumber) +
                    ": " + key + " must be a boolean");
            if (key == "overlay")
                parsed.overlay = value;
            else if (key == "paused")
                parsed.paused = value;
            else
                parsed.attached = value;
        } else if (key == "multiplier") {
            long long value{};
            if (!parseInteger(valueText, value) || value < 2 || value > 4)
                return fail(error, "line " + std::to_string(lineNumber) +
                    ": multiplier must be 2, 3 or 4");
            parsed.multiplier = static_cast<unsigned>(value);
        } else if (key == "fill_fps" || key == "target_fps") {
            long long value{};
            if (!parseInteger(valueText, value) || value < 0 || value > 1000)
                return fail(error, "line " + std::to_string(lineNumber) +
                    ": " + key + " must be between 0 and 1000");
            if (key == "fill_fps")
                parsed.fillFps = static_cast<unsigned>(value);
            else
                parsed.targetFps = static_cast<unsigned>(value);
        } else if (key == "max_presented_fps") {
            long long value{};
            if (!parseInteger(valueText, value) ||
                (value != -1 && value != 0 && (value < 20 || value > 1000)))
                return fail(error, "line " + std::to_string(lineNumber) +
                    ": max_presented_fps must be -1, 0 or between 20 and 1000");
            parsed.maxPresentedFps = static_cast<int>(value);
        }
        // Unknown keys are ignored for forward compatibility.
    }
    state = parsed;
    return true;
}

std::string serialize(const State& state) {
    std::string result;
    auto line = [&result](const std::string& key, const std::string& value) {
        result += key + " = " + value + "\n";
    };
    line("pid", std::to_string(state.pid));
    if (state.attached)
        line("attached", *state.attached ? "true" : "false");
    if (state.overlay)
        line("overlay", *state.overlay ? "true" : "false");
    if (state.paused)
        line("paused", *state.paused ? "true" : "false");
    if (state.multiplier)
        line("multiplier", std::to_string(*state.multiplier));
    if (state.fillFps)
        line("fill_fps", std::to_string(*state.fillFps));
    if (state.targetFps)
        line("target_fps", std::to_string(*state.targetFps));
    if (state.maxPresentedFps)
        line("max_presented_fps", std::to_string(*state.maxPresentedFps));
    return result;
}

bool load(const std::filesystem::path& path, State& state,
          std::string* error) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        if (ec)
            return false;
        return false;
    }
    std::ifstream file(path);
    if (!file.is_open()) {
        if (error)
            *error = path.string() + ": cannot open";
        return false;
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    if (!file.good() && !file.eof()) {
        if (error)
            *error = path.string() + ": read failed";
        return false;
    }
    std::string parseError;
    if (!parse(contents.str(), state, parseError)) {
        if (error)
            *error = path.string() + ": " + parseError;
        return false;
    }
    return true;
}

bool store(const std::filesystem::path& path, const State& state,
           std::string* error) {
    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        if (error)
            *error = path.parent_path().string() + ": " + ec.message();
        return false;
    }
    const std::string temporary =
        path.string() + ".tmp." + std::to_string(static_cast<long long>(::getpid()));
    {
        std::ofstream out{temporary, std::ios::trunc};
        if (!out.is_open()) {
            if (error)
                *error = temporary + ": cannot write";
            return false;
        }
        out << serialize(state);
        out.close();
        if (!out) {
            if (error)
                *error = temporary + ": write failed";
            std::filesystem::remove(temporary, ec);
            return false;
        }
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec) {
        if (error)
            *error = path.string() + ": " + ec.message();
        std::filesystem::remove(temporary, ec);
        return false;
    }
    return true;
}

bool clear(const std::filesystem::path& path, std::string* error) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        if (error)
            *error = path.string() + ": " + ec.message();
        return false;
    }
    return true;
}

}
