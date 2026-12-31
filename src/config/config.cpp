/* SPDX-License-Identifier: MIT */

#include "config.hpp"
#include "plugin/plugin_registry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace openfg::config {

namespace {

    struct Value {
        enum class Type { String, Integer, Float, Boolean, Array } type{Type::String};
        std::string string;
        long long integer{};
        double floating{};
        bool boolean{};
        std::vector<Value> array;
    };

    Value makeBoolean(bool value) {
        Value result;
        result.type = Value::Type::Boolean;
        result.boolean = value;
        return result;
    }

    Value makeString(std::string value) {
        Value result;
        result.type = Value::Type::String;
        result.string = std::move(value);
        return result;
    }

    Value makeInteger(long long value) {
        Value result;
        result.type = Value::Type::Integer;
        result.integer = value;
        return result;
    }

    Value makeFloat(double value) {
        Value result;
        result.type = Value::Type::Float;
        result.floating = value;
        return result;
    }

    std::string_view trim(std::string_view text) {
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
            text.remove_prefix(1);
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
            text.remove_suffix(1);
        return text;
    }

    // Removes a trailing comment, taking quoted strings into account.
    std::string stripComment(const std::string& line) {
        bool basic{false};
        bool literal{false};
        bool escaped{false};
        for (size_t i = 0; i < line.size(); i++) {
            const char c = line[i];
            if (basic) {
                if (escaped)
                    escaped = false;
                else if (c == '\\')
                    escaped = true;
                else if (c == '"')
                    basic = false;
                continue;
            }
            if (literal) {
                if (c == '\'')
                    literal = false;
                continue;
            }
            if (c == '"')
                basic = true;
            else if (c == '\'')
                literal = true;
            else if (c == '#')
                return line.substr(0, i);
        }
        return line;
    }

    class Parser {
    public:
        Parser(std::string_view line, std::filesystem::path path, unsigned lineNumber)
            : m_line(line), m_path(std::move(path)), m_lineNumber(lineNumber) {}

        Value parse() {
            this->skipSpace();
            Value value = this->parseValue();
            this->skipSpace();
            if (this->m_pos != this->m_line.size())
                this->fail("unexpected trailing characters");
            return value;
        }

        [[noreturn]] void fail(const std::string& message) const {
            throw std::runtime_error(
                this->m_path.string() + ":" + std::to_string(this->m_lineNumber) +
                ": " + message);
        }

    private:
        void skipSpace() {
            while (this->m_pos < this->m_line.size() &&
                   std::isspace(static_cast<unsigned char>(this->m_line[this->m_pos])))
                this->m_pos++;
        }

        Value parseValue() {
            if (this->m_pos >= this->m_line.size())
                this->fail("missing value");

            const char c = this->m_line[this->m_pos];
            if (c == '"')
                return this->parseBasicString();
            if (c == '\'')
                return this->parseLiteralString();
            if (c == '[')
                return this->parseArray();
            if (this->m_line.compare(this->m_pos, 4, "true") == 0) {
                this->m_pos += 4;
                return makeBoolean(true);
            }
            if (this->m_line.compare(this->m_pos, 5, "false") == 0) {
                this->m_pos += 5;
                return makeBoolean(false);
            }
            return this->parseNumber();
        }

        Value parseBasicString() {
            this->m_pos++; // opening quote
            std::string result;
            while (this->m_pos < this->m_line.size()) {
                const char c = this->m_line[this->m_pos++];
                if (c == '"')
                    return makeString(std::move(result));
                if (c != '\\') {
                    result.push_back(c);
                    continue;
                }
                if (this->m_pos >= this->m_line.size())
                    this->fail("unterminated escape sequence");
                const char escape = this->m_line[this->m_pos++];
                switch (escape) {
                    case '"': result.push_back('"'); break;
                    case '\\': result.push_back('\\'); break;
                    case 'n': result.push_back('\n'); break;
                    case 't': result.push_back('\t'); break;
                    case 'r': result.push_back('\r'); break;
                    case 'b': result.push_back('\b'); break;
                    case 'f': result.push_back('\f'); break;
                    default:
                        this->fail(std::string("unsupported escape '\\") + escape + "'");
                }
            }
            this->fail("unterminated string");
        }

        Value parseLiteralString() {
            this->m_pos++; // opening quote
            const size_t end = this->m_line.find('\'', this->m_pos);
            if (end == std::string_view::npos)
                this->fail("unterminated literal string");
            const std::string result(this->m_line.substr(this->m_pos, end - this->m_pos));
            this->m_pos = end + 1;
            return makeString(result);
        }

        Value parseArray() {
            this->m_pos++; // opening bracket
            Value result;
            result.type = Value::Type::Array;
            this->skipSpace();
            if (this->m_pos < this->m_line.size() && this->m_line[this->m_pos] == ']') {
                this->m_pos++;
                return result;
            }
            while (true) {
                this->skipSpace();
                result.array.push_back(this->parseValue());
                this->skipSpace();
                if (this->m_pos >= this->m_line.size())
                    this->fail("unterminated array");
                const char c = this->m_line[this->m_pos++];
                if (c == ']')
                    return result;
                if (c != ',')
                    this->fail("expected ',' or ']' in array");
                this->skipSpace();
                if (this->m_pos < this->m_line.size() && this->m_line[this->m_pos] == ']') {
                    this->m_pos++;
                    return result;
                }
            }
        }

        Value parseNumber() {
            const size_t start = this->m_pos;
            if (this->m_pos < this->m_line.size() && this->m_line[this->m_pos] == '-')
                this->m_pos++;
            const size_t integerStart = this->m_pos;
            while (this->m_pos < this->m_line.size() &&
                   std::isdigit(static_cast<unsigned char>(this->m_line[this->m_pos])))
                this->m_pos++;
            bool floating{false};
            if (this->m_pos < this->m_line.size() &&
                this->m_line[this->m_pos] == '.') {
                floating = true;
                this->m_pos++;
                const size_t fractionStart = this->m_pos;
                while (this->m_pos < this->m_line.size() &&
                       std::isdigit(static_cast<unsigned char>(this->m_line[this->m_pos])))
                    this->m_pos++;
                if (this->m_pos == fractionStart)
                    this->fail("invalid floating-point number");
            }
            if (this->m_pos == integerStart)
                this->fail("expected a string, number, boolean or array");
            if (this->m_pos < this->m_line.size() &&
                (this->m_line[this->m_pos] == 'e' ||
                 this->m_line[this->m_pos] == 'E')) {
                floating = true;
                this->m_pos++;
                if (this->m_pos < this->m_line.size() &&
                    (this->m_line[this->m_pos] == '+' ||
                     this->m_line[this->m_pos] == '-'))
                    this->m_pos++;
                const size_t exponentStart = this->m_pos;
                while (this->m_pos < this->m_line.size() &&
                       std::isdigit(static_cast<unsigned char>(this->m_line[this->m_pos])))
                    this->m_pos++;
                if (this->m_pos == exponentStart)
                    this->fail("invalid floating-point exponent");
            }
            const std::string text(this->m_line.substr(start, this->m_pos - start));
            try {
                if (!floating)
                    return makeInteger(std::stoll(text));
                return makeFloat(std::stod(text));
            } catch (...) {
                this->fail("invalid number '" + text + "'");
            }
        }

        std::string_view m_line;
        std::filesystem::path m_path;
        unsigned m_lineNumber{};
        size_t m_pos{};
    };

    const Value* findValue(const std::vector<std::pair<std::string, Value>>& values,
        const std::string& section, const std::string& key) {
        for (const auto& [fullKey, value] : values) {
            if (fullKey == section + "." + key)
                return &value;
        }
        return nullptr;
    }

    bool getBool(const std::vector<std::pair<std::string, Value>>& values,
        const std::string& section, const std::string& key, bool& result,
        std::string& error) {
        const Value* value = findValue(values, section, key);
        if (!value)
            return true;
        if (value->type != Value::Type::Boolean) {
            error = "[" + section + "] " + key + " must be a boolean";
            return false;
        }
        result = value->boolean;
        return true;
    }

    bool getString(const std::vector<std::pair<std::string, Value>>& values,
        const std::string& section, const std::string& key, std::string& result,
        std::string& error) {
        const Value* value = findValue(values, section, key);
        if (!value)
            return true;
        if (value->type != Value::Type::String) {
            error = "[" + section + "] " + key + " must be a string";
            return false;
        }
        result = value->string;
        return true;
    }

    bool getUnsigned(const std::vector<std::pair<std::string, Value>>& values,
        const std::string& section, const std::string& key, unsigned& result,
        std::string& error) {
        const Value* value = findValue(values, section, key);
        if (!value)
            return true;
        if (value->type != Value::Type::Integer || value->integer < 0) {
            error = "[" + section + "] " + key + " must be a non-negative integer";
            return false;
        }
        result = static_cast<unsigned>(value->integer);
        return true;
    }

    bool getInt(const std::vector<std::pair<std::string, Value>>& values,
        const std::string& section, const std::string& key, int& result,
        std::string& error) {
        const Value* value = findValue(values, section, key);
        if (!value)
            return true;
        if (value->type != Value::Type::Integer ||
            value->integer < std::numeric_limits<int>::min() ||
            value->integer > std::numeric_limits<int>::max()) {
            error = "[" + section + "] " + key + " must be an integer";
            return false;
        }
        result = static_cast<int>(value->integer);
        return true;
    }

    bool getFloat(const std::vector<std::pair<std::string, Value>>& values,
        const std::string& section, const std::string& key, float& result,
        std::string& error) {
        const Value* value = findValue(values, section, key);
        if (!value)
            return true;
        double number{};
        if (value->type == Value::Type::Float)
            number = value->floating;
        else if (value->type == Value::Type::Integer)
            number = static_cast<double>(value->integer);
        else {
            error = "[" + section + "] " + key + " must be a number";
            return false;
        }
        if (!std::isfinite(number) ||
            number < -std::numeric_limits<float>::max() ||
            number > std::numeric_limits<float>::max()) {
            error = "[" + section + "] " + key + " must be finite";
            return false;
        }
        result = static_cast<float>(number);
        return true;
    }

    bool getStringArray(const std::vector<std::pair<std::string, Value>>& values,
        const std::string& section, const std::string& key,
        std::vector<std::string>& result, std::string& error) {
        const Value* value = findValue(values, section, key);
        if (!value)
            return true;
        if (value->type != Value::Type::Array) {
            error = "[" + section + "] " + key + " must be an array of strings";
            return false;
        }
        result.clear();
        for (const Value& item : value->array) {
            if (item.type != Value::Type::String) {
                error = "[" + section + "] " + key + " must contain only strings";
                return false;
            }
            result.push_back(item.string);
        }
        return true;
    }

    std::optional<bool> envBool(const char* name) {
        const char* text = std::getenv(name);
        if (!text || !*text)
            return std::nullopt;
        std::string value(text);
        std::transform(value.begin(), value.end(), value.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (value == "0" || value == "false" || value == "off" || value == "no")
            return false;
        return true;
    }

    std::optional<long long> envInt(const char* name) {
        const char* text = std::getenv(name);
        if (!text || !*text)
            return std::nullopt;
        char* end{};
        const long long value = std::strtoll(text, &end, 10);
        if (!end || *end != '\0')
            return std::nullopt;
        return value;
    }

    bool patternMatch(std::string_view pattern, std::string_view text) {
        // Iterative wildcard match with '*' and '?', case-insensitive.
        size_t p{0};
        size_t t{0};
        size_t star{std::string_view::npos};
        size_t retry{0};
        auto equal = [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                std::tolower(static_cast<unsigned char>(b));
        };
        while (t < text.size()) {
            if (p < pattern.size() && (pattern[p] == '?' || equal(pattern[p], text[t]))) {
                p++;
                t++;
            } else if (p < pattern.size() && pattern[p] == '*') {
                star = p++;
                retry = t;
            } else if (star != std::string_view::npos) {
                p = star + 1;
                t = ++retry;
            } else {
                return false;
            }
        }
        while (p < pattern.size() && pattern[p] == '*')
            p++;
        return p == pattern.size();
    }

    bool listMatches(const std::vector<std::string>& patterns,
        const std::vector<std::string>& names) {
        for (const std::string& pattern : patterns) {
            // Patterns copied from Windows paths often contain backslashes.
            // Process names are basenames, so also try the final component.
            const size_t separator = pattern.find_last_of("/\\");
            const std::string base = separator == std::string::npos
                ? pattern
                : pattern.substr(separator + 1);
            for (const std::string& name : names) {
                if (patternMatch(pattern, name) || patternMatch(base, name))
                    return true;
            }
        }
        return false;
    }

    std::string basename(std::string_view path) {
        const size_t slash = path.find_last_of('/');
        return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
    }

    bool endsWithExe(std::string_view text) {
        if (text.size() < 4)
            return false;
        std::string suffix(text.substr(text.size() - 4));
        std::transform(suffix.begin(), suffix.end(), suffix.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return suffix == ".exe";
    }

    void addName(std::vector<std::string>& names, const std::string& name) {
        if (name.empty())
            return;
        for (const std::string& existing : names) {
            if (patternMatch(name, existing) && patternMatch(existing, name))
                return;
        }
        names.push_back(name);
    }

    std::string readFile(const std::filesystem::path& path) {
        std::ifstream file(path);
        if (!file.is_open())
            throw std::runtime_error(path.string() + ": cannot open");
        std::ostringstream contents;
        contents << file.rdbuf();
        return contents.str();
    }

}

std::filesystem::path defaultPath() {
    if (const char* config = std::getenv("OPENFG_CONFIG"); config && *config)
        return config;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
        return std::filesystem::path(xdg) / "openfg" / "conf.toml";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".config" / "openfg" / "conf.toml";
    return "/etc/openfg/conf.toml";
}

bool validate(const Config& config, std::string& error) {
    if (config.multiplier < 2 || config.multiplier > 4) {
        error = "openfg.multiplier must be 2, 3 or 4";
        return false;
    }
    if (config.targetFps != 0 && (config.targetFps < 20 || config.targetFps > 1000)) {
        error = "openfg.target_fps must be 0 (always generate) or between 20 and 1000";
        return false;
    }
    if (config.maxPresentedFps != -1 && config.maxPresentedFps != 0 &&
        (config.maxPresentedFps < 20 || config.maxPresentedFps > 1000)) {
        error = "openfg.max_presented_fps must be -1 (display refresh), "
            "0 (off) or between 20 and 1000";
        return false;
    }
    const bool generatorPlugin = config.generator.starts_with("plugin:") &&
        openfg::plugin::validId(
            std::string_view(config.generator).substr(7));
    if (config.generator != "flow" && config.generator != "ffx" &&
        config.generator != "blend" && config.generator != "hold" &&
        config.generator != "off" && !generatorPlugin) {
        error = "openfg.generator must be flow, ffx, blend, hold, off or "
            "plugin:<id>";
        return false;
    }
    if (config.pacing != "adaptive" && config.pacing != "capped") {
        error = "openfg.pacing must be adaptive or capped";
        return false;
    }
    if (config.extraSwapchainImages != "auto" &&
        config.extraSwapchainImages != "always" &&
        config.extraSwapchainImages != "never") {
        error = "openfg.extra_swapchain_images must be auto, always or never";
        return false;
    }
    if (config.presentMode != "keep" && config.presentMode != "mailbox") {
        error = "openfg.present_mode must be keep or mailbox";
        return false;
    }
    if (config.minSourceFps > 240) {
        error = "openfg.min_source_fps must be 0 (off) or between 1 and 240";
        return false;
    }
    if (config.gpu.empty()) {
        error = "openfg.gpu must not be empty (use \"auto\" for the default device)";
        return false;
    }
    if (config.gpu.find_first_of(" \t\r\n") != std::string::npos) {
        error = "openfg.gpu must not contain whitespace";
        return false;
    }
    if (config.fillFps < -1.0 || config.fillFps > 1000.0) {
        error = "openfg.fill_fps must be -1 (display refresh), 0 (off) "
            "or between 1 and 1000";
        return false;
    }
    if (config.benchmarkPath.find_first_of("\r\n") != std::string::npos) {
        error = "openfg.benchmark_path must be a single-line path";
        return false;
    }
    auto validHotkey = [](const std::string& value) {
        if (value.size() > 120)
            return false;
        for (const unsigned char c : value) {
            if (c < 0x20 || c == 0x7f)
                return false;
        }
        return true;
    };
    if (!validHotkey(config.hotkeys.toggleOverlay) ||
        !validHotkey(config.hotkeys.pauseGeneration) ||
        !validHotkey(config.hotkeys.toggleOsd)) {
        error = "hotkey bindings must be printable and at most 120 characters";
        return false;
    }
    if (config.video.multiplier < 2 || config.video.multiplier > 4) {
        error = "video.multiplier must be 2, 3 or 4";
        return false;
    }
    if (config.video.targetFps != 0 &&
        (config.video.targetFps < 20 || config.video.targetFps > 1000)) {
        error = "video.target_fps must be 0 (always generate) or between 20 and 1000";
        return false;
    }
    for (const auto& pattern : config.video.processes) {
        if (pattern.empty()) {
            error = "video.processes contains an empty pattern";
            return false;
        }
    }
    const auto& overlay = config.overlayOptions;
    static const std::set<std::string> positions{
        "top-left", "top-center", "top-right",
        "middle-left", "middle-center", "middle-right",
        "bottom-left", "bottom-center", "bottom-right"
    };
    if (!positions.count(overlay.position)) {
        error = "overlay.position must be top/middle/bottom + left/center/right";
        return false;
    }
    if (overlay.margin > 512) {
        error = "overlay.margin must be between 0 and 512";
        return false;
    }
    if (overlay.opacity > 100) {
        error = "overlay.opacity must be between 0 and 100";
        return false;
    }
    if (overlay.size > 4) {
        error = "overlay.size must be 0 (auto) or between 1 and 4";
        return false;
    }
    if (overlay.font != "pixel" && overlay.font != "compact") {
        error = "overlay.font must be pixel or compact";
        return false;
    }
    if (overlay.detail != "compact" && overlay.detail != "normal" &&
        overlay.detail != "detailed") {
        error = "overlay.detail must be compact, normal or detailed";
        return false;
    }
    if (overlay.theme.size() > 256 ||
        overlay.theme.find_first_of("\r\n") != std::string::npos) {
        error = "overlay.theme must be a single-line name or path";
        return false;
    }
    if (overlay.items.empty()) {
        error = "overlay.items must contain at least one item";
        return false;
    }
    static const std::set<std::string> overlayItems{
        "fps", "real_fps", "gen_fps", "frametime", "p50", "p95", "p99",
        "jitter", "ratio", "low1", "low01", "mode", "state", "fill",
        "gate", "overhead", "graph"
    };
    for (const auto& item : overlay.items) {
        if (!overlayItems.count(item)) {
            error = "overlay.items contains unknown item '" + item + "'";
            return false;
        }
    }
    const auto& scaler = config.scaler;
    if (scaler.backend != "auto" && scaler.backend != "gamescope" &&
        scaler.backend != "standalone") {
        error = "scaler.backend must be auto, gamescope or standalone";
        return false;
    }
    static const std::set<std::string> scalerFilters{
        "easu", "easu+rcas", "passthrough", "neural", "hybrid"
    };
    const bool scalerPlugin = scaler.filter.starts_with("plugin:") &&
        openfg::plugin::validId(std::string_view(scaler.filter).substr(7));
    if (!scalerFilters.count(scaler.filter) && !scalerPlugin) {
        error = "scaler.filter must be easu, easu+rcas, passthrough, neural, "
            "hybrid or plugin:<id>";
        return false;
    }
    if (scaler.preset != "balanced" && scaler.preset != "quality" &&
        scaler.preset != "low-cost") {
        error = "scaler.preset must be balanced, quality or low-cost";
        return false;
    }
    if (scaler.tileSize < 8 || scaler.tileSize > 256 ||
        scaler.tileSize % 8 != 0) {
        error = "scaler.tile_size must be a multiple of 8 in 8..256";
        return false;
    }
    if (!std::isfinite(scaler.sharpness) ||
        scaler.sharpness < 0.0F || scaler.sharpness > 20.0F) {
        error = "scaler.sharpness must be 0..20";
        return false;
    }
    if (!std::isfinite(scaler.detailGain) ||
        scaler.detailGain < 0.0F || scaler.detailGain > 4.0F) {
        error = "scaler.detail_gain must be 0..4";
        return false;
    }
    if (!std::isfinite(scaler.neuralSharpen) ||
        scaler.neuralSharpen < 0.0F || scaler.neuralSharpen > 4.0F) {
        error = "scaler.neural_sharpen must be 0..4";
        return false;
    }
    if (!std::isfinite(scaler.flickerWeight) ||
        scaler.flickerWeight < 0.0F) {
        error = "scaler.flicker_weight must be non-negative";
        return false;
    }
    if (!std::isfinite(scaler.maxNeuralArea) ||
        scaler.maxNeuralArea < 0.0F || scaler.maxNeuralArea > 1.0F) {
        error = "scaler.max_neural_area must be 0..1";
        return false;
    }
    if (scaler.neuralEnabled &&
        (scaler.filter == "hybrid" || scaler.filter == "neural")) {
        if (scaler.model.empty()) {
            error = "scaler.model is required when neural_enabled is true";
            return false;
        }
        if (scaler.filter == "hybrid" && scaler.gate.empty()) {
            error = "scaler.gate is required for the hybrid filter";
            return false;
        }
    }
    return true;
}

LoadResult parse(const std::string& text, const std::filesystem::path& path) {
    LoadResult result;
    result.path = path;
    result.found = true;

    std::vector<std::pair<std::string, Value>> values;
    std::set<std::string> seen;
    std::string section;

    try {
        std::istringstream stream(text);
        std::string raw;
        unsigned lineNumber{0};
        while (std::getline(stream, raw)) {
            lineNumber++;
            if (!raw.empty() && raw.back() == '\r')
                raw.pop_back();
            std::string line = stripComment(raw);
            std::string_view view = trim(line);
            if (view.empty())
                continue;

            if (view.front() == '[') {
                if (view.back() != ']')
                    throw std::runtime_error(
                        path.string() + ":" + std::to_string(lineNumber) +
                        ": unterminated section header");
                section = std::string(trim(view.substr(1, view.size() - 2)));
                if (section.empty())
                    throw std::runtime_error(
                        path.string() + ":" + std::to_string(lineNumber) +
                        ": empty section name");
                // Legacy [processes] is accepted below and ignored; the
                // saved games list and profiles control activation now.
                if (section != "openfg" && section != "overlay" &&
                    section != "processes" && section != "video" &&
                    section != "hotkeys" && section != "scaler")
                    throw std::runtime_error(
                        path.string() + ":" + std::to_string(lineNumber) +
                        ": unknown section [" + section + "]");
                continue;
            }

            const size_t equals = view.find('=');
            if (equals == std::string_view::npos)
                throw std::runtime_error(
                    path.string() + ":" + std::to_string(lineNumber) +
                    ": expected 'key = value'");
            const std::string key(trim(view.substr(0, equals)));
            if (key.empty())
                throw std::runtime_error(
                    path.string() + ":" + std::to_string(lineNumber) + ": empty key");

            std::string valueText(trim(view.substr(equals + 1)));
            // Allow arrays to continue on following lines until the bracket
            // closes. Strings cannot span lines in this subset.
            while (!valueText.empty() && valueText.front() == '[') {
                int depth{0};
                bool inString{false};
                bool escaped{false};
                char quote{};
                for (char c : valueText) {
                    if (inString) {
                        if (escaped)
                            escaped = false;
                        else if (c == '\\') {
                            escaped = true;
                        } else if (c == quote) {
                            inString = false;
                        }
                    } else if (c == '"' || c == '\'') {
                        inString = true;
                        quote = c;
                    } else if (c == '[') {
                        depth++;
                    } else if (c == ']') {
                        depth--;
                    }
                }
                if (depth <= 0)
                    break;
                std::string more;
                if (!std::getline(stream, more)) {
                    throw std::runtime_error(
                        path.string() + ":" + std::to_string(lineNumber) +
                        ": unterminated array");
                }
                lineNumber++;
                if (!more.empty() && more.back() == '\r')
                    more.pop_back();
                valueText += " " + std::string(trim(stripComment(more)));
            }

            Parser parser(valueText, path, lineNumber);
            Value value = parser.parse();

            const std::string fullKey =
                (section.empty() ? std::string{} : section + ".") + key;
            if (seen.count(fullKey))
                throw std::runtime_error(
                    path.string() + ":" + std::to_string(lineNumber) +
                    ": duplicate key '" + fullKey + "'");
            seen.insert(fullKey);
            values.emplace_back(fullKey, std::move(value));
        }

        // Reject unknown keys, so typos are reported instead of silently
        // ignored. This also catches keys outside any section.
        static const std::set<std::string> known{
            "openfg.enabled", "openfg.gpu", "openfg.cross_gpu",
            "openfg.multiplier", "openfg.fill_fps", "openfg.overlay",
            "openfg.target_fps", "openfg.max_presented_fps",
            "openfg.performance_mode", "openfg.generator", "openfg.pacing",
            "openfg.extra_swapchain_images", "openfg.present_mode",
            "openfg.min_source_fps", "openfg.latency_governor",
            "openfg.present_timing", "openfg.benchmark",
            "openfg.benchmark_path", "openfg.debug",
            "overlay.position", "overlay.margin", "overlay.opacity",
            "overlay.size", "overlay.font", "overlay.detail",
            "overlay.theme", "overlay.single_line",
            "overlay.items",
            "processes.include", "processes.exclude",
            "video.processes", "video.multiplier", "video.target_fps",
            "video.performance_mode", "video.safe",
            "hotkeys.toggle_overlay", "hotkeys.pause_generation",
            "hotkeys.toggle_osd",
            "scaler.backend", "scaler.neural_enabled", "scaler.filter",
            "scaler.preset", "scaler.tile_size", "scaler.sharpness",
            "scaler.detail_gain", "scaler.neural_sharpen",
            "scaler.flicker_weight", "scaler.max_neural_area", "scaler.model",
            "scaler.gate"
        };
        for (const auto& [key, value] : values) {
            (void)value;
            if (!known.count(key))
                throw std::runtime_error(path.string() + ": unknown key '" + key + "'");
        }

        std::string error;
        Config& config = result.config;
        int fillFps{0};
        if (!getBool(values, "openfg", "enabled", config.enabled, error) ||
            !getString(values, "openfg", "gpu", config.gpu, error) ||
            !getBool(values, "openfg", "cross_gpu", config.crossGpu, error) ||
            !getUnsigned(values, "openfg", "multiplier", config.multiplier, error) ||
            !getUnsigned(values, "openfg", "target_fps", config.targetFps, error) ||
            !getInt(values, "openfg", "max_presented_fps", config.maxPresentedFps, error) ||
            !getBool(values, "openfg", "performance_mode", config.performanceMode, error) ||
            !getString(values, "openfg", "generator", config.generator, error) ||
            !getString(values, "openfg", "pacing", config.pacing, error) ||
            !getString(values, "openfg", "extra_swapchain_images",
                config.extraSwapchainImages, error) ||
            !getString(values, "openfg", "present_mode",
                config.presentMode, error) ||
            !getUnsigned(values, "openfg", "min_source_fps",
                config.minSourceFps, error) ||
            !getBool(values, "openfg", "latency_governor",
                config.latencyGovernor, error) ||
            !getBool(values, "openfg", "present_timing", config.presentTiming, error) ||
            !getBool(values, "openfg", "benchmark", config.benchmark, error) ||
            !getString(values, "openfg", "benchmark_path",
                config.benchmarkPath, error) ||
            !getBool(values, "openfg", "debug", config.debug, error) ||
            !getInt(values, "openfg", "fill_fps", fillFps, error) ||
            !getBool(values, "openfg", "overlay", config.overlay, error) ||
            !getString(values, "overlay", "position",
                config.overlayOptions.position, error) ||
            !getUnsigned(values, "overlay", "margin",
                config.overlayOptions.margin, error) ||
            !getUnsigned(values, "overlay", "opacity",
                config.overlayOptions.opacity, error) ||
            !getUnsigned(values, "overlay", "size",
                config.overlayOptions.size, error) ||
            !getString(values, "overlay", "font",
                config.overlayOptions.font, error) ||
            !getString(values, "overlay", "detail",
                config.overlayOptions.detail, error) ||
            !getString(values, "overlay", "theme",
                config.overlayOptions.theme, error) ||
            !getBool(values, "overlay", "single_line",
                config.overlayOptions.singleLine, error) ||
            !getStringArray(values, "overlay", "items",
                config.overlayOptions.items, error) ||
            !getStringArray(values, "video", "processes", config.video.processes, error) ||
            !getUnsigned(values, "video", "multiplier", config.video.multiplier, error) ||
            !getUnsigned(values, "video", "target_fps", config.video.targetFps, error) ||
            !getBool(values, "video", "performance_mode", config.video.performanceMode, error) ||
            !getBool(values, "video", "safe", config.video.safe, error) ||
            !getString(values, "hotkeys", "toggle_overlay", config.hotkeys.toggleOverlay, error) ||
            !getString(values, "hotkeys", "pause_generation", config.hotkeys.pauseGeneration, error) ||
            !getString(values, "hotkeys", "toggle_osd", config.hotkeys.toggleOsd, error) ||
            !getString(values, "scaler", "backend", config.scaler.backend, error) ||
            !getBool(values, "scaler", "neural_enabled",
                config.scaler.neuralEnabled, error) ||
            !getString(values, "scaler", "filter", config.scaler.filter, error) ||
            !getString(values, "scaler", "preset", config.scaler.preset, error) ||
            !getUnsigned(values, "scaler", "tile_size", config.scaler.tileSize, error) ||
            !getFloat(values, "scaler", "sharpness", config.scaler.sharpness, error) ||
            !getFloat(values, "scaler", "detail_gain", config.scaler.detailGain, error) ||
            !getFloat(values, "scaler", "neural_sharpen", config.scaler.neuralSharpen, error) ||
            !getFloat(values, "scaler", "flicker_weight", config.scaler.flickerWeight, error) ||
            !getFloat(values, "scaler", "max_neural_area", config.scaler.maxNeuralArea, error) ||
            !getString(values, "scaler", "model", config.scaler.model, error) ||
            !getString(values, "scaler", "gate", config.scaler.gate, error))
            throw std::runtime_error(path.string() + ": " + error);
        config.fillFps = static_cast<double>(fillFps);

        if (!validate(config, error))
            throw std::runtime_error(path.string() + ": " + error);
    } catch (const std::exception& exception) {
        result.error = exception.what();
        result.config = Config{};
    }

    return result;
}

LoadResult load(const std::filesystem::path& path) {
    const std::filesystem::path resolved = path.empty() ? defaultPath() : path;
    LoadResult result;

    std::error_code ec;
    if (!std::filesystem::exists(resolved, ec)) {
        result.path = resolved;
        result.found = false;
    } else {
        try {
            result = parse(readFile(resolved), resolved);
        } catch (const std::exception& exception) {
            result.path = resolved;
            result.found = true;
            result.error = exception.what();
            result.config = Config{};
        }
    }

    // Environment overrides apply even without a config file, which keeps the
    // old ad-hoc workflow working for testing.
    Config& config = result.config;
    if (const auto value = envBool("OPENFG_ENABLE"); value)
        config.enabled = *value;
    if (const char* gpu = std::getenv("OPENFG_GPU"); gpu && *gpu)
        config.gpu = gpu;
    if (const auto value = envBool("OPENFG_CROSS_GPU"); value)
        config.crossGpu = *value;
    if (const auto value = envInt("OPENFG_MULTIPLIER"); value) {
        if (*value >= 2 && *value <= 4)
            config.multiplier = static_cast<unsigned>(*value);
        else
            result.warnings.push_back("OPENFG_MULTIPLIER must be 2, 3 or 4; ignored");
    }
    if (const auto value = envInt("OPENFG_FILL_FPS"); value) {
        if (*value >= -1 && *value <= 1000)
            config.fillFps = static_cast<double>(*value);
        else
            result.warnings.push_back(
                "OPENFG_FILL_FPS must be -1, 0 or between 1 and 1000; ignored");
    }
    if (const auto value = envBool("OPENFG_OVERLAY"); value)
        config.overlay = *value;
    if (const auto value = envInt("OPENFG_TARGET_FPS"); value) {
        if (*value >= 0 && *value <= 1000)
            config.targetFps = static_cast<unsigned>(*value);
        else
            result.warnings.push_back("OPENFG_TARGET_FPS must be between 0 and 1000; ignored");
    }
    if (const auto value = envInt("OPENFG_MAX_PRESENTED_FPS"); value) {
        if (*value == -1 || *value == 0 || (*value >= 20 && *value <= 1000))
            config.maxPresentedFps = static_cast<int>(*value);
        else
            result.warnings.push_back(
                "OPENFG_MAX_PRESENTED_FPS must be -1, 0 or between 20 and 1000; ignored");
    }
    if (const auto value = envBool("OPENFG_PERFORMANCE_MODE"); value)
        config.performanceMode = *value;
    if (const char* generator = std::getenv("OPENFG_GENERATOR");
        generator && *generator) {
        const std::string value{generator};
        if (value == "ffx" || value == "flow" || value == "blend" ||
            value == "hold" || value == "off")
            config.generator = value;
        else
            result.warnings.push_back(
                "OPENFG_GENERATOR must be ffx, flow, blend, hold or off; ignored");
    }
    if (const char* pacing = std::getenv("OPENFG_PACING"); pacing && *pacing) {
        const std::string value{pacing};
        if (value == "adaptive" || value == "capped")
            config.pacing = value;
        else
            result.warnings.push_back(
                "OPENFG_PACING must be adaptive or capped; ignored");
    }
    if (const char* images = std::getenv("OPENFG_EXTRA_SWAPCHAIN_IMAGES");
        images && *images) {
        const std::string value{images};
        if (value == "auto" || value == "always" || value == "never")
            config.extraSwapchainImages = value;
        else
            result.warnings.push_back(
                "OPENFG_EXTRA_SWAPCHAIN_IMAGES must be auto, always or never; ignored");
    }
    if (const char* presentMode = std::getenv("OPENFG_PRESENT_MODE");
        presentMode && *presentMode) {
        const std::string value{presentMode};
        if (value == "keep" || value == "mailbox")
            config.presentMode = value;
        else
            result.warnings.push_back(
                "OPENFG_PRESENT_MODE must be keep or mailbox; ignored");
    }
    if (const auto value = envInt("OPENFG_MIN_SOURCE_FPS"); value) {
        if (*value >= 0 && *value <= 240)
            config.minSourceFps = static_cast<unsigned>(*value);
        else
            result.warnings.push_back(
                "OPENFG_MIN_SOURCE_FPS must be between 0 and 240; ignored");
    }
    if (const auto value = envBool("OPENFG_LATENCY_GOVERNOR"); value)
        config.latencyGovernor = *value;
    if (const auto value = envBool("OPENFG_PRESENT_TIMING"); value)
        config.presentTiming = *value;
    if (const auto value = envBool("OPENFG_BENCHMARK"); value)
        config.benchmark = *value;
    if (const char* path = std::getenv("OPENFG_BENCHMARK_PATH"); path && *path)
        config.benchmarkPath = path;
    if (const auto value = envBool("OPENFG_DEBUG"); value)
        config.debug = *value;

    if (result.error.empty()) {
        if (config.crossGpu && config.gpu == "auto")
            result.warnings.push_back(
                "cross_gpu needs an explicit gpu (for example 0000:01:00.0); "
                "\"auto\" selects the application's GPU");
    }

    if (result.error.empty()) {
        std::string error;
        if (!validate(config, error))
            result.error = resolved.string() + ": " + error;
    }

    return result;
}

namespace {
    std::filesystem::path profilePath(const std::vector<std::string>& names);
}

LoadResult reloadProcessConfig() {
    // An explicit config path wins over the per-game profile directory.
    if (const char* explicitConfig = std::getenv("OPENFG_CONFIG");
        explicitConfig && *explicitConfig)
        return load();
    static const auto profile = [] {
        const auto names = processNames();
        return profilePath(names);
    }();
    if (profile.empty())
        return load();
    auto loaded = load(profile);
    loaded.profile = true;
    return loaded;
}

const LoadResult& processConfig() {
    static const LoadResult result = reloadProcessConfig();
    return result;
}

std::vector<std::string> processNames() {
    std::vector<std::string> names;

    char exe[4096]{};
    const ssize_t length = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (length > 0)
        addName(names, basename(std::string_view(exe, static_cast<size_t>(length))));

    if (std::ifstream cmdline{"/proc/self/cmdline"}) {
        std::string arg;
        bool first{true};
        while (std::getline(cmdline, arg, '\0')) {
            if (arg.empty())
                continue;
            if (first) {
                addName(names, basename(arg));
                first = false;
            }
            if (endsWithExe(arg))
                addName(names, basename(arg));
        }
    }

    // Wine/Proton maps the game executable; that name is usually what users
    // put in the include list.
    if (std::ifstream maps{"/proc/self/maps"}) {
        std::string line;
        while (std::getline(maps, line)) {
            std::istringstream fields(line);
            std::string address;
            std::string permissions;
            std::string offset;
            std::string device;
            std::string inode;
            if (!(fields >> address >> permissions >> offset >> device >> inode))
                continue;
            std::string path;
            std::getline(fields, path);
            path = std::string{trim(path)};
            if (endsWithExe(path))
                addName(names, basename(path));
        }
    }

    return names;
}

namespace {
    std::string lower(std::string value) {
        std::transform(value.begin(), value.end(), value.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value;
    }

    std::filesystem::path profilesDirectory() {
        if (const char* profileDir = std::getenv("OPENFG_PROFILE_DIR");
            profileDir && *profileDir)
            return profileDir;
        if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
            return std::filesystem::path(xdg) / "openfg" / "profiles";
        if (const char* home = std::getenv("HOME"); home && *home)
            return std::filesystem::path(home) / ".config" / "openfg" / "profiles";
        return "/etc/openfg/profiles";
    }

    std::filesystem::path profilePath(const std::vector<std::string>& names) {
        if (names.empty())
            return {};
        const auto directory = profilesDirectory();
        std::error_code ec;
        if (!std::filesystem::is_directory(directory, ec))
            return {};

        // Prefer a Wine/Proton .exe name over the loader process name.
        std::vector<std::string> ordered;
        for (const auto& name : names)
            if (name.size() > 4 && lower(name).ends_with(".exe"))
                ordered.push_back(name);
        for (const auto& name : names) {
            if (std::find(ordered.begin(), ordered.end(), name) == ordered.end())
                ordered.push_back(name);
        }

        for (const auto& name : ordered) {
            const auto wanted = lower(name);
            for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
                if (ec)
                    break;
                if (!entry.is_regular_file(ec) || entry.path().extension() != ".toml")
                    continue;
                if (lower(entry.path().stem().string()) == wanted)
                    return entry.path();
            }
        }
        return {};
    }

    std::filesystem::path gamesFile() {
        if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
            return std::filesystem::path(xdg) / "openfg" / "games.json";
        if (const char* home = std::getenv("HOME"); home && *home)
            return std::filesystem::path(home) / ".config" / "openfg" / "games.json";
        return "/etc/openfg/games.json";
    }

    std::string processBasename(std::string_view value) {
        const size_t separator = value.find_last_of("/\\");
        return std::string(separator == std::string_view::npos
            ? value : value.substr(separator + 1));
    }

    bool jsonString(const std::string& text, size_t quote, std::string& out,
                    size_t& end) {
        if (quote >= text.size() || text[quote] != '"')
            return false;
        out.clear();
        for (size_t i = quote + 1; i < text.size(); i++) {
            const char c = text[i];
            if (c == '"') {
                end = i + 1;
                return true;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (++i >= text.size())
                return false;
            const char escaped = text[i];
            switch (escaped) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (i + 4 >= text.size())
                        return false;
                    unsigned value{};
                    for (size_t j = 1; j <= 4; j++) {
                        const char h = text[i + j];
                        value <<= 4;
                        if (h >= '0' && h <= '9') value |= static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') value |= static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') value |= static_cast<unsigned>(h - 'A' + 10);
                        else return false;
                    }
                    i += 4;
                    if (value < 0x80)
                        out.push_back(static_cast<char>(value));
                    else
                        out.push_back('?');
                    break;
                }
                default: out.push_back(escaped); break;
            }
        }
        return false;
    }
}

bool isVideoPlayer(const std::string& name) {
    std::string base = lower(processBasename(name));
    if (base.size() > 4 && base.ends_with(".exe"))
        base.resize(base.size() - 4);
    static const std::set<std::string> players{
        "mpv", "mpvnet", "vlc", "mplayer", "smplayer", "celluloid",
        "haruna", "totem", "kodi", "mpc-hc", "mpc-hc64", "potplayer",
        "mpc-be", "mpc-be64"
    };
    return players.count(base) != 0;
}

bool matchesVideoProfile(const Config& config,
                         const std::vector<std::string>& names) {
    for (const auto& name : names)
        if (isVideoPlayer(name))
            return true;
    return listMatches(config.video.processes, names);
}

std::filesystem::path profilePathFor(
    const std::vector<std::string>& names) {
    return profilePath(names);
}

bool savedGameMatches(const std::vector<std::string>& names) {
    if (names.empty())
        return false;
    std::ifstream file(gamesFile());
    if (!file.is_open())
        return false;
    std::ostringstream contents;
    contents << file.rdbuf();
    const std::string text = contents.str();
    size_t pos{0};
    while ((pos = text.find("\"process\"", pos)) != std::string::npos) {
        // A JSON key follows '{', ',' or '[' (ignoring whitespace); skip a
        // string value that happens to equal "process".
        size_t previous = pos;
        while (previous > 0 &&
               std::isspace(static_cast<unsigned char>(text[previous - 1])))
            previous--;
        const bool keyPosition = previous == 0 ||
            text[previous - 1] == '{' || text[previous - 1] == ',' ||
            text[previous - 1] == '[';
        size_t i = pos + 9;
        if (!keyPosition) {
            pos = i;
            continue;
        }
        while (i < text.size() &&
               std::isspace(static_cast<unsigned char>(text[i])))
            i++;
        if (i >= text.size() || text[i] != ':') {
            pos = i;
            continue;
        }
        i++;
        while (i < text.size() &&
               std::isspace(static_cast<unsigned char>(text[i])))
            i++;
        std::string saved;
        size_t end{};
        if (!jsonString(text, i, saved, end)) {
            pos = i;
            continue;
        }
        pos = end;
        const std::string target = lower(processBasename(saved));
        if (target.empty())
            continue;
        for (const auto& name : names) {
            if (lower(processBasename(name)) == target)
                return true;
        }
    }
    return false;
}

Config withVideoProfile(const Config& config, const std::vector<std::string>& names) {
    Config result = config;
    result.videoSafe = false;
    if (!matchesVideoProfile(result, names))
        return result;
    result.multiplier = result.video.multiplier;
    result.targetFps = result.video.targetFps;
    result.performanceMode = result.video.performanceMode;
    result.videoSafe = result.video.safe;
    return result;
}

std::string defaultFile() {
    return R"(# openfg configuration
#
# enabled = true starts saved games (games.json), detected video players and
# per-game profiles. OPENFG_ENABLE=1 forces it for one launch. Live window
# attach from the control panel works even when enabled = false.
# The file is read once per process, early in device startup.

[openfg]
enabled = false

# Vulkan device used for interpolation: "auto", a PCI address such as
# "0000:01:00.0", a device name, or "vendor:device".
gpu = "auto"

# true: run the backend on the GPU above and share frames with the display
# GPU over DMA-BUF. false: run on the display GPU with OpaqueFd.
cross_gpu = false

# Generated frames per real frame: 2, 3 or 4.
multiplier = 2

# Fill generated frames to this presented rate: 0 = off, -1 = detected display
# refresh (fractional pacing up to the multiplier), or an explicit 1..1000 fps.
# The multiplier above remains the max generated frames per real frame.
fill_fps = 0

# Show the diagnostic overlay (real and generated frames per second).
overlay = false

# Manual activation threshold. 0 = no manual threshold; the fill target or
# presented cap still applies. Above the effective threshold the layer stays
# off.
target_fps = 0

# Cap presented frames per second. -1 = detected display refresh, 0 = off, or
# an explicit value such as 165. With fill_fps active this clamps the fill
# target; otherwise it sets the automatic source gate = this / multiplier.
max_presented_fps = 0

# Half-resolution flow: for flow it also narrows refinement; for ffx it runs
# the five-level half-size FidelityFX search. About 2x faster, softer edges.
performance_mode = false

# Generator: ffx (AMD FidelityFX optical flow, default), flow (openfg optical
# flow), blend (linear A/B), hold (repeat the current frame), or off (layer
# loaded but no generation; useful for timing). Devices without FidelityFX
# subgroup/format support fall back to flow with a log line.
generator = "ffx"

# Generation pacing. "adaptive" waits out the measured threshold dwell;
# "capped" assumes the app is capped at refresh / multiplier and starts
# generating immediately, with only the over-refresh stop as a safety.
pacing = "adaptive"

# Extra swapchain images give the layer more free images for 3x/4x and fill.
# "auto" adds visible images to non-sRGB swapchains. On sRGB swapchains it
# reserves hidden images while keeping the application-visible image count
# unchanged (some native Vulkan games, for example Path of Exile 2, crash
# when their count or acquire indices change). "always" exposes extra images
# on every swapchain, "never" leaves the application's count everywhere.
extra_swapchain_images = "auto"

# Present mode policy. "keep" leaves the application's mode untouched.
# "mailbox" requests MAILBOX instead of FIFO/FIFO_RELAXED/IMMEDIATE when the
# surface supports it, so inserted frames are not throttled to every second
# refresh. This changes the application's requested mode; use it for
# experiments and test tearing and latency on your display/compositor before
# making it a default.
present_mode = "keep"

# Minimum source fps floor. Generation stays off while the measured source
# rate is below this value (0 = off), avoiding interpolation on loading
# screens and heavily GPU-bound scenes.
min_source_fps = 0

# Adaptive latency governor. When generated work misses its fence more often
# than the display cadence allows, insert fewer frames (down to zero) and
# recover after a calm period. Off by default while the heuristic is tuned.
latency_governor = false

# Enable present-id/wait instrumentation. This can make the compositor pace
# presents, so leave it off for normal use.
present_timing = false

# Record benchmark mode while active: per-frame CSV samples plus a JSON
# summary with p50/p95/p99 frame times, 1%/0.1% lows, jitter, overhead and
# per-mode buckets. Can also be toggled live from the OSD, CLI control file or
# the control panel. Requires the layer to be active.
benchmark = false

# Benchmark CSV/JSON path or prefix. Empty = automatic file under
# $XDG_STATE_HOME/openfg/benchmark/. A .csv or .json suffix selects the pair.
benchmark_path = ""

# Log generated frames and present results to stderr.
debug = false

[overlay]
# Where the in-game diagnostic overlay sits: top/middle/bottom plus
# left/center/right, for example bottom-left or top-right.
position = "bottom-left"

# Pixel margin from the chosen edges. 0 = automatic.
margin = 0

# Whole-overlay opacity in percent (0..100).
opacity = 90

# Text scale: 0 = automatic from frame height, or 1..4.
size = 0

# Built-in bitmap font: "pixel" (5x7) or "compact" (3x5).
font = "pixel"

# How much each item prints: "compact", "normal" or "detailed".
detail = "normal"

# User-made theme id or path. "default" is the neutral black/white palette.
# Theme files are simple TOML; see docs/THEMING.md and ~/.config/openfg/themes/.
theme = "default"

# Join the selected text items on one line ("a | b | c") instead of one line
# per item.
single_line = false

# One line per selected item (or pipe-separated with single_line), in order.
# Items: fps, real_fps, gen_fps, frametime, p50, p95, p99, jitter, ratio,
#        low1, low01, mode, state, fill, gate, overhead, graph.
items = ["fps", "mode", "state"]

[video]
# Video players (mpv, VLC with a Vulkan output, etc.) are detected
# automatically and use this profile when enabled. Extra process names can be
# listed here; a per-game profile can also select video mode.
processes = []

multiplier = 4
target_fps = 0
performance_mode = false

# Detect scene cuts and show the current frame instead of blending them.
safe = true

[scaler]
# Defaults for the companion openfg-scaler app. Command-line flags override.
# backend = "auto" prefers the patched Gamescope backend when available and
# falls back to the standalone PipeWire overlay otherwise; "gamescope" and
# "standalone" force a backend.
# EASU+RCAS is the safe baseline. Neural hybrid upscaling is experimental,
# opt-in, and needs a compatible Vulkan GPU plus a downloaded model package
# (model.ofg and its gate JSON). It is ignored unless neural_enabled = true.
backend = "auto"
neural_enabled = false
filter = "easu+rcas"
preset = "balanced"
tile_size = 16
sharpness = 4.0
detail_gain = 1.0
neural_sharpen = 0.0
flicker_weight = 0.0
max_neural_area = 0.06
model = ""
gate = ""

[hotkeys]
# Global shortcuts registered by openfg-tray. Qt key sequence syntax; an
# empty string disables that shortcut. They act on the active game only.
toggle_overlay = "Meta+Shift+O"
pause_generation = "Meta+Shift+G"
toggle_osd = "Meta+Shift+F"
)";
}

std::string toToml(const Config& config) {
    auto quote = [](const std::string& value) {
        std::string result{"\""};
        for (char c : value) {
            switch (c) {
                case '"': result += "\\\""; break;
                case '\\': result += "\\\\"; break;
                case '\n': result += "\\n"; break;
                case '\t': result += "\\t"; break;
                case '\r': result += "\\r"; break;
                default: result.push_back(c);
            }
        }
        result += '"';
        return result;
    };
    auto list = [&](const std::vector<std::string>& values) {
        std::string result{"["};
        for (size_t i = 0; i < values.size(); i++) {
            if (i)
                result += ", ";
            result += quote(values[i]);
        }
        result += ']';
        return result;
    };

    std::string result;
    result += "[openfg]\n";
    result += std::string("enabled = ") + (config.enabled ? "true" : "false") + "\n";
    result += "gpu = " + quote(config.gpu) + "\n";
    result += std::string("cross_gpu = ") + (config.crossGpu ? "true" : "false") + "\n";
    result += "multiplier = " + std::to_string(config.multiplier) + "\n";
    result += "fill_fps = " + std::to_string(
        static_cast<long long>(std::llround(config.fillFps))) + "\n";
    result += std::string("overlay = ") + (config.overlay ? "true" : "false") + "\n";
    result += "target_fps = " + std::to_string(config.targetFps) + "\n";
    result += "max_presented_fps = " + std::to_string(config.maxPresentedFps) + "\n";
    result += std::string("performance_mode = ") +
        (config.performanceMode ? "true" : "false") + "\n";
    result += "generator = " + quote(config.generator) + "\n";
    result += "pacing = " + quote(config.pacing) + "\n";
    result += "extra_swapchain_images = " + quote(config.extraSwapchainImages) + "\n";
    result += "present_mode = " + quote(config.presentMode) + "\n";
    result += "min_source_fps = " + std::to_string(config.minSourceFps) + "\n";
    result += std::string("latency_governor = ") +
        (config.latencyGovernor ? "true" : "false") + "\n";
    result += std::string("present_timing = ") +
        (config.presentTiming ? "true" : "false") + "\n";
    result += std::string("benchmark = ") +
        (config.benchmark ? "true" : "false") + "\n";
    result += "benchmark_path = " + quote(config.benchmarkPath) + "\n";
    result += std::string("debug = ") + (config.debug ? "true" : "false") + "\n\n";
    result += "[overlay]\n";
    result += "position = " + quote(config.overlayOptions.position) + "\n";
    result += "margin = " + std::to_string(config.overlayOptions.margin) + "\n";
    result += "opacity = " + std::to_string(config.overlayOptions.opacity) + "\n";
    result += "size = " + std::to_string(config.overlayOptions.size) + "\n";
    result += "font = " + quote(config.overlayOptions.font) + "\n";
    result += "detail = " + quote(config.overlayOptions.detail) + "\n";
    result += "theme = " + quote(config.overlayOptions.theme) + "\n";
    result += std::string("single_line = ") +
        (config.overlayOptions.singleLine ? "true" : "false") + "\n";
    result += "items = " + list(config.overlayOptions.items) + "\n\n";
    result += "[video]\n";
    result += "processes = " + list(config.video.processes) + "\n";
    result += "multiplier = " + std::to_string(config.video.multiplier) + "\n";
    result += "target_fps = " + std::to_string(config.video.targetFps) + "\n";
    result += std::string("performance_mode = ") +
        (config.video.performanceMode ? "true" : "false") + "\n";
    result += std::string("safe = ") + (config.video.safe ? "true" : "false") + "\n\n";
    result += "[scaler]\n";
    result += "backend = " + quote(config.scaler.backend) + "\n";
    result += std::string("neural_enabled = ") +
        (config.scaler.neuralEnabled ? "true" : "false") + "\n";
    result += "filter = " + quote(config.scaler.filter) + "\n";
    result += "preset = " + quote(config.scaler.preset) + "\n";
    result += "tile_size = " + std::to_string(config.scaler.tileSize) + "\n";
    result += "sharpness = " + std::to_string(config.scaler.sharpness) + "\n";
    result += "detail_gain = " + std::to_string(config.scaler.detailGain) + "\n";
    result += "neural_sharpen = " + std::to_string(config.scaler.neuralSharpen) + "\n";
    result += "flicker_weight = " + std::to_string(config.scaler.flickerWeight) + "\n";
    result += "max_neural_area = " + std::to_string(config.scaler.maxNeuralArea) + "\n";
    result += "model = " + quote(config.scaler.model) + "\n";
    result += "gate = " + quote(config.scaler.gate) + "\n\n";
    result += "[hotkeys]\n";
    result += "toggle_overlay = " + quote(config.hotkeys.toggleOverlay) + "\n";
    result += "pause_generation = " + quote(config.hotkeys.pauseGeneration) + "\n";
    result += "toggle_osd = " + quote(config.hotkeys.toggleOsd) + "\n";
    return result;
}

}
