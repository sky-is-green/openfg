/* SPDX-License-Identifier: MIT */

#include "theme.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <string_view>

namespace openfg::config {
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
            [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
        return text;
    }

    std::string stripComment(const std::string& line) {
        bool inString{false};
        bool escaped{false};
        char quote{};
        for (size_t i = 0; i < line.size(); i++) {
            const char c = line[i];
            if (inString) {
                if (escaped)
                    escaped = false;
                else if (c == '\\')
                    escaped = true;
                else if (c == quote)
                    inString = false;
            } else if (c == '"' || c == '\'') {
                inString = true;
                quote = c;
            } else if (c == '#') {
                return line.substr(0, i);
            }
        }
        return line;
    }

    bool parseQuoted(const std::string& value, std::string& out) {
        if (value.size() < 2)
            return false;
        const char quote = value.front();
        if ((quote != '"' && quote != '\'') || value.back() != quote)
            return false;
        std::string result;
        for (size_t i = 1; i + 1 < value.size(); i++) {
            const char c = value[i];
            if (quote == '"' && c == '\\') {
                if (++i + 1 > value.size())
                    return false;
                result.push_back(value[i]);
            } else {
                result.push_back(c);
            }
        }
        out = std::move(result);
        return true;
    }

    int hexDigit(char c) {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    }

    bool endsWithToml(const std::string& text) {
        return lower(text).ends_with(".toml");
    }

    std::filesystem::path expandHome(const std::string& value) {
        if (!value.empty() && value.front() == '~') {
            if (const char* home = std::getenv("HOME"); home && *home)
                return std::filesystem::path(home) / value.substr(
                    value.size() > 1 && value[1] == '/' ? 2 : 1);
        }
        return std::filesystem::path(value);
    }

}

std::filesystem::path themesDir() {
    if (const char* overrideDir = std::getenv("OPENFG_THEMES_DIR");
        overrideDir && *overrideDir)
        return overrideDir;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
        return std::filesystem::path(xdg) / "openfg" / "themes";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".config" / "openfg" / "themes";
    return "/etc/openfg/themes";
}

OverlayTheme defaultOverlayTheme() {
    return OverlayTheme{};
}

bool parseThemeColor(const std::string& text, uint32_t& color,
    std::string* error) {
    if (text.size() != 7 && text.size() != 9) {
        if (error)
            *error = "color must be #RRGGBB or #RRGGBBAA";
        return false;
    }
    if (text.front() != '#') {
        if (error)
            *error = "color must start with '#'";
        return false;
    }
    uint32_t value = 0;
    for (size_t i = 1; i < text.size(); i++) {
        const int digit = hexDigit(text[i]);
        if (digit < 0) {
            if (error)
                *error = "color contains a non-hex digit";
            return false;
        }
        value = (value << 4) | static_cast<uint32_t>(digit);
    }
    if (text.size() == 7)
        value = (value << 8) | 0xffu;
    color = value;
    return true;
}

OverlayThemeResult parseOverlayTheme(const std::string& text,
    const std::string& fallbackName) {
    OverlayThemeResult result;
    result.theme = defaultOverlayTheme();
    result.theme.name = fallbackName;

    std::istringstream stream(text);
    std::string raw;
    unsigned lineNumber{0};
    while (std::getline(stream, raw)) {
        lineNumber++;
        if (!raw.empty() && raw.back() == '\r')
            raw.pop_back();
        const std::string line = trim(stripComment(raw));
        if (line.empty())
            continue;
        if (line.front() == '[') {
            if (line != "[theme]") {
                result.error = "line " + std::to_string(lineNumber) +
                    ": only the optional [theme] section is supported";
                return result;
            }
            continue;
        }
        const size_t equals = line.find('=');
        if (equals == std::string::npos) {
            result.error = "line " + std::to_string(lineNumber) +
                ": expected key = value";
            return result;
        }
        const std::string key = trim(line.substr(0, equals));
        const std::string valueText = trim(line.substr(equals + 1));
        std::string value;
        if (!parseQuoted(valueText, value)) {
            result.error = "line " + std::to_string(lineNumber) +
                ": value must be a quoted string";
            return result;
        }
        if (key == "name") {
            if (value.empty()) {
                result.error = "line " + std::to_string(lineNumber) +
                    ": name must not be empty";
                return result;
            }
            result.theme.name = value;
        } else if (key == "background" || key == "text" || key == "graph") {
            uint32_t color{};
            std::string colorError;
            if (!parseThemeColor(value, color, &colorError)) {
                result.error = "line " + std::to_string(lineNumber) +
                    ": " + key + ": " + colorError;
                return result;
            }
            if (key == "background")
                result.theme.background = color;
            else if (key == "text")
                result.theme.text = color;
            else
                result.theme.graph = color;
        } else {
            result.error = "line " + std::to_string(lineNumber) +
                ": unknown theme key '" + key + "'";
            return result;
        }
    }
    return result;
}

OverlayThemeResult loadOverlayTheme(const std::string& idOrPath) {
    OverlayThemeResult result;
    result.theme = defaultOverlayTheme();
    if (idOrPath.empty() || lower(idOrPath) == "default")
        return result;

    std::filesystem::path path;
    if (idOrPath.find_first_of("/\\") != std::string::npos ||
        endsWithToml(idOrPath)) {
        path = expandHome(idOrPath);
    } else {
        path = themesDir() / (idOrPath + ".toml");
    }

    std::ifstream file(path);
    if (!file.is_open()) {
        result.error = path.string() + ": cannot open theme";
        return result;
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    const std::string fallbackName = path.stem().string();
    result = parseOverlayTheme(contents.str(), fallbackName);
    if (!result.error.empty())
        result.error = path.string() + ": " + result.error;
    return result;
}

std::vector<std::pair<std::string, std::string>> listOverlayThemes() {
    std::vector<std::pair<std::string, std::string>> result;
    const auto directory = themesDir();
    std::error_code error;
    std::filesystem::directory_iterator iterator(directory, error);
    if (error)
        return result;
    for (const auto& entry : iterator) {
        if (!entry.is_regular_file(error))
            continue;
        if (lower(entry.path().extension().string()) != ".toml")
            continue;
        const std::string id = entry.path().stem().string();
        if (id.empty())
            continue;
        std::string label = id;
        std::ifstream file(entry.path());
        if (file.is_open()) {
            std::ostringstream contents;
            contents << file.rdbuf();
            const auto parsed = parseOverlayTheme(contents.str(), id);
            if (parsed.error.empty())
                label = parsed.theme.name;
        }
        result.emplace_back(id, label);
    }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace openfg::config
