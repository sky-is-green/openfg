/* SPDX-License-Identifier: MIT */

#include "plugin/plugin_registry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace openfg::plugin {
namespace {

    struct JsonValue {
        enum class Type { Null, String, Number, Boolean, Object, Array } type{
            Type::Null};
        std::string string;
        double number{};
        bool boolean{};
        std::map<std::string, JsonValue> object;
        std::vector<JsonValue> array;
    };

    class JsonParser {
    public:
        JsonParser(std::string text, std::string path)
            : m_text(std::move(text)), m_path(std::move(path)) {}

        JsonValue parse() {
            skipSpace();
            JsonValue value = parseValue();
            skipSpace();
            if (m_pos != m_text.size())
                fail("trailing characters");
            return value;
        }

    private:
        [[noreturn]] void fail(const std::string& message) const {
            throw std::runtime_error(
                m_path + ": invalid plugin manifest: " + message);
        }

        void skipSpace() {
            while (m_pos < m_text.size() &&
                   std::isspace(static_cast<unsigned char>(m_text[m_pos])))
                m_pos++;
        }

        char peek() const {
            if (m_pos >= m_text.size())
                fail("unexpected end of file");
            return m_text[m_pos];
        }

        char take() {
            const char c = peek();
            m_pos++;
            return c;
        }

        void expect(char expected) {
            if (take() != expected)
                fail(std::string("expected '") + expected + "'");
        }

        std::string parseString() {
            expect('"');
            std::string result;
            while (m_pos < m_text.size()) {
                const unsigned char c =
                    static_cast<unsigned char>(m_text[m_pos++]);
                if (c == '"')
                    return result;
                if (c == '\\') {
                    if (m_pos >= m_text.size())
                        fail("unterminated escape");
                    const char escape = m_text[m_pos++];
                    switch (escape) {
                        case '"': result.push_back('"'); break;
                        case '\\': result.push_back('\\'); break;
                        case '/': result.push_back('/'); break;
                        case 'b': result.push_back('\b'); break;
                        case 'f': result.push_back('\f'); break;
                        case 'n': result.push_back('\n'); break;
                        case 'r': result.push_back('\r'); break;
                        case 't': result.push_back('\t'); break;
                        case 'u': {
                            if (m_pos + 4 > m_text.size())
                                fail("bad unicode escape");
                            unsigned code{};
                            for (int i = 0; i < 4; i++) {
                                const char digit = m_text[m_pos++];
                                code <<= 4;
                                if (digit >= '0' && digit <= '9')
                                    code |= static_cast<unsigned>(digit - '0');
                                else if (digit >= 'a' && digit <= 'f')
                                    code |= static_cast<unsigned>(
                                        digit - 'a' + 10);
                                else if (digit >= 'A' && digit <= 'F')
                                    code |= static_cast<unsigned>(
                                        digit - 'A' + 10);
                                else
                                    fail("bad unicode escape");
                            }
                            if (code < 0x80) {
                                result.push_back(static_cast<char>(code));
                            } else if (code < 0x800) {
                                result.push_back(static_cast<char>(
                                    0xC0 | (code >> 6)));
                                result.push_back(static_cast<char>(
                                    0x80 | (code & 0x3F)));
                            } else {
                                result.push_back(static_cast<char>(
                                    0xE0 | (code >> 12)));
                                result.push_back(static_cast<char>(
                                    0x80 | ((code >> 6) & 0x3F)));
                                result.push_back(static_cast<char>(
                                    0x80 | (code & 0x3F)));
                            }
                            break;
                        }
                        default:
                            fail("unsupported escape");
                    }
                } else if (c < 0x20) {
                    fail("control character in string");
                } else {
                    result.push_back(static_cast<char>(c));
                }
            }
            fail("unterminated string");
        }

        JsonValue parseNumber() {
            const size_t start = m_pos;
            if (m_text[m_pos] == '-')
                m_pos++;
            while (m_pos < m_text.size() &&
                   std::isdigit(static_cast<unsigned char>(m_text[m_pos])))
                m_pos++;
            if (m_pos < m_text.size() && m_text[m_pos] == '.') {
                m_pos++;
                while (m_pos < m_text.size() &&
                       std::isdigit(
                           static_cast<unsigned char>(m_text[m_pos])))
                    m_pos++;
            }
            if (m_pos < m_text.size() &&
                (m_text[m_pos] == 'e' || m_text[m_pos] == 'E')) {
                m_pos++;
                if (m_pos < m_text.size() &&
                    (m_text[m_pos] == '+' || m_text[m_pos] == '-'))
                    m_pos++;
                while (m_pos < m_text.size() &&
                       std::isdigit(
                           static_cast<unsigned char>(m_text[m_pos])))
                    m_pos++;
            }
            if (m_pos == start)
                fail("expected a number");
            JsonValue value;
            value.type = JsonValue::Type::Number;
            try {
                value.number = std::stod(m_text.substr(start, m_pos - start));
            } catch (...) {
                fail("invalid number");
            }
            return value;
        }

        JsonValue parseObject() {
            expect('{');
            JsonValue value;
            value.type = JsonValue::Type::Object;
            skipSpace();
            if (peek() == '}') {
                m_pos++;
                return value;
            }
            while (true) {
                skipSpace();
                std::string key = parseString();
                skipSpace();
                expect(':');
                skipSpace();
                if (value.object.count(key))
                    fail("duplicate key '" + key + "'");
                value.object.emplace(std::move(key), parseValue());
                skipSpace();
                const char c = take();
                if (c == '}')
                    return value;
                if (c != ',')
                    fail("expected ',' or '}'");
            }
        }

        JsonValue parseArray() {
            expect('[');
            JsonValue value;
            value.type = JsonValue::Type::Array;
            skipSpace();
            if (peek() == ']') {
                m_pos++;
                return value;
            }
            while (true) {
                skipSpace();
                value.array.push_back(parseValue());
                skipSpace();
                const char c = take();
                if (c == ']')
                    return value;
                if (c != ',')
                    fail("expected ',' or ']'");
            }
        }

        JsonValue parseValue() {
            skipSpace();
            const char c = peek();
            if (c == '"') {
                JsonValue value;
                value.type = JsonValue::Type::String;
                value.string = parseString();
                return value;
            }
            if (c == '{')
                return parseObject();
            if (c == '[')
                return parseArray();
            if (m_text.compare(m_pos, 4, "true") == 0) {
                m_pos += 4;
                JsonValue value;
                value.type = JsonValue::Type::Boolean;
                value.boolean = true;
                return value;
            }
            if (m_text.compare(m_pos, 5, "false") == 0) {
                m_pos += 5;
                JsonValue value;
                value.type = JsonValue::Type::Boolean;
                value.boolean = false;
                return value;
            }
            if (m_text.compare(m_pos, 4, "null") == 0) {
                m_pos += 4;
                return {};
            }
            if (c == '-' || std::isdigit(static_cast<unsigned char>(c)))
                return parseNumber();
            fail("expected a JSON value");
        }

        std::string m_text;
        std::string m_path;
        size_t m_pos{};
    };

    std::string readFile(const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary);
        if (!file)
            throw std::runtime_error(
                path.string() + ": cannot open plugin manifest");
        std::ostringstream contents;
        contents << file.rdbuf();
        return contents.str();
    }

    const JsonValue* field(
        const JsonValue& object,
        const std::string& key,
        JsonValue::Type type,
        bool required,
        const std::filesystem::path& manifest,
        std::string& error
    ) {
        const auto found = object.object.find(key);
        if (found == object.object.end()) {
            if (required)
                error = manifest.string() + ": missing '" + key + "'";
            return nullptr;
        }
        if (found->second.type != type) {
            error = manifest.string() + ": '" + key + "' has the wrong type";
            return nullptr;
        }
        return &found->second;
    }

    std::string manifestString(
        const JsonValue& object,
        const std::string& key,
        bool required,
        const std::filesystem::path& manifest,
        std::string& error
    ) {
        const auto* value = field(
            object, key, JsonValue::Type::String, required, manifest, error);
        if (!value)
            return {};
        return value->string;
    }

    bool manifestInteger(
        const JsonValue& object,
        const std::string& key,
        long long& result,
        bool required,
        const std::filesystem::path& manifest,
        std::string& error
    ) {
        const auto* value = field(
            object, key, JsonValue::Type::Number, required, manifest, error);
        if (!value)
            return !required;
        if (!std::isfinite(value->number) ||
            std::floor(value->number) != value->number ||
            value->number < -1.0e9 || value->number > 1.0e9) {
            error = manifest.string() + ": '" + key + "' must be an integer";
            return false;
        }
        result = static_cast<long long>(value->number);
        return true;
    }

    bool manifestBool(
        const JsonValue& object,
        const std::string& key,
        bool fallback,
        const std::filesystem::path& manifest,
        std::string& error
    ) {
        const auto* value = field(
            object, key, JsonValue::Type::Boolean, false, manifest, error);
        if (error.size())
            return fallback;
        return value ? value->boolean : fallback;
    }

    bool pathInside(
        const std::filesystem::path& directory,
        const std::filesystem::path& candidate
    ) {
        std::error_code ec;
        const auto base = std::filesystem::weakly_canonical(directory, ec);
        if (ec)
            return false;
        const auto path = std::filesystem::weakly_canonical(candidate, ec);
        if (ec)
            return false;
        auto baseIt = base.begin();
        auto pathIt = path.begin();
        for (; baseIt != base.end(); ++baseIt, ++pathIt) {
            if (pathIt == path.end() || *baseIt != *pathIt)
                return false;
        }
        return true;
    }

} // namespace

const char* kindName(Kind kind) {
    return kind == Kind::Upscaler ? "upscaler" : "generator";
}

const char* kindDirectory(Kind kind) {
    return kind == Kind::Upscaler ? "upscalers" : "generators";
}

std::filesystem::path pluginsDir() {
    if (const char* override = std::getenv("OPENFG_PLUGINS_DIR");
        override && *override)
        return std::filesystem::path(override);
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg)
        return std::filesystem::path(xdg) / "openfg" / "plugins";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".local" / "share" / "openfg" /
            "plugins";
    return "/tmp/openfg/plugins";
}

bool validId(std::string_view id) {
    if (id.empty() || id.size() > 96 || id == "." || id == "..")
        return false;
    for (const char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
            c == '_' || c == '-';
        if (!ok)
            return false;
    }
    return true;
}

bool parseManifest(
    const std::filesystem::path& manifest,
    Kind expectedKind,
    Info& out,
    std::string& error
) {
    error.clear();
    try {
        const auto root = JsonParser(readFile(manifest), manifest.string())
            .parse();
        if (root.type != JsonValue::Type::Object) {
            error = manifest.string() + ": manifest must be a JSON object";
            return false;
        }
        const auto format = manifestString(
            root, "format", true, manifest, error);
        if (error.size())
            return false;
        if (format != "openfg-plugin") {
            error = manifest.string() + ": format must be \"openfg-plugin\"";
            return false;
        }
        long long manifestVersion{};
        if (!manifestInteger(root, "manifest_version", manifestVersion, true,
                manifest, error))
            return false;
        if (error.size())
            return false;
        if (manifestVersion != 1) {
            error = manifest.string() + ": unsupported manifest_version " +
                std::to_string(manifestVersion);
            return false;
        }
        const auto id = manifestString(root, "id", true, manifest, error);
        if (error.size())
            return false;
        if (!validId(id)) {
            error = manifest.string() + ": invalid plugin id";
            return false;
        }
        const auto directory = manifest.parent_path();
        if (directory.filename().empty() ||
            directory.filename().string() != id) {
            error = manifest.string() +
                ": plugin id must match its directory name";
            return false;
        }
        const auto name = manifestString(root, "name", true, manifest, error);
        if (error.size())
            return false;
        if (name.empty()) {
            error = manifest.string() + ": name must not be empty";
            return false;
        }
        const auto kindText = manifestString(
            root, "kind", true, manifest, error);
        if (error.size())
            return false;
        Kind kind{};
        if (kindText == "upscaler")
            kind = Kind::Upscaler;
        else if (kindText == "generator")
            kind = Kind::Generator;
        else {
            error = manifest.string() +
                ": kind must be \"upscaler\" or \"generator\"";
            return false;
        }
        if (kind != expectedKind) {
            error = manifest.string() + ": expected a " +
                kindName(expectedKind) + " plugin, found " + kindText;
            return false;
        }
        long long abi{};
        if (!manifestInteger(root, "abi", abi, true, manifest, error))
            return false;
        if (error.size())
            return false;
        if (abi != 1) {
            error = manifest.string() + ": unsupported plugin abi " +
                std::to_string(abi);
            return false;
        }
        const auto libraryText = manifestString(
            root, "library", true, manifest, error);
        if (error.size())
            return false;
        const std::filesystem::path relative(libraryText);
        if (libraryText.empty() || relative.is_absolute()) {
            error = manifest.string() +
                ": library must be a relative path inside the plugin folder";
            return false;
        }
        for (const auto& part : relative) {
            if (part == "..") {
                error = manifest.string() +
                    ": library must stay inside the plugin folder";
                return false;
            }
        }
        const auto library = directory / relative;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(library, ec) ||
            !pathInside(directory, library)) {
            error = manifest.string() + ": plugin library not found: " +
                library.string();
            return false;
        }
        long long scale{};
        if (!manifestInteger(root, "scale", scale, false, manifest, error))
            return false;
        if (error.size())
            return false;
        if (scale != 0 && (scale < 2 || scale > 4)) {
            error = manifest.string() + ": scale must be 0 or 2..4";
            return false;
        }
        const bool hdr = manifestBool(root, "hdr", false, manifest, error);
        if (error.size())
            return false;

        out = Info{
            .kind = kind,
            .id = id,
            .name = name,
            .version = manifestString(
                root, "plugin_version", false, manifest, error),
            .license = manifestString(
                root, "license", false, manifest, error),
            .description = manifestString(
                root, "description", false, manifest, error),
            .abi = static_cast<unsigned>(abi),
            .scale = static_cast<unsigned>(scale),
            .hdr = hdr,
            .directory = directory,
            .manifest = manifest,
            .library = std::filesystem::weakly_canonical(library, ec)
        };
        if (error.size())
            return false;
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool findPlugin(
    Kind kind,
    const std::string& id,
    Info& out,
    std::string& error
) {
    error.clear();
    if (!validId(id)) {
        error = "invalid plugin id '" + id + "'";
        return false;
    }
    const auto directory = pluginsDir() / kindDirectory(kind) / id;
    const auto manifest = directory / "openfg-plugin.json";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(manifest, ec)) {
        error = "plugin '" + id + "' (" + kindName(kind) +
            ") is not installed; expected " + manifest.string();
        return false;
    }
    return parseManifest(manifest, kind, out, error);
}

std::vector<Info> listPlugins(Kind kind, std::vector<std::string>* errors) {
    std::vector<Info> result;
    const auto root = pluginsDir() / kindDirectory(kind);
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec))
        return result;
    for (std::filesystem::directory_iterator it(root, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec))
            continue;
        const auto manifest = it->path() / "openfg-plugin.json";
        if (!std::filesystem::is_regular_file(manifest, ec))
            continue;
        Info info;
        std::string error;
        if (parseManifest(manifest, kind, info, error)) {
            result.push_back(std::move(info));
        } else if (errors) {
            errors->push_back(std::move(error));
        }
    }
    std::sort(result.begin(), result.end(), [](const Info& a, const Info& b) {
        return a.id < b.id;
    });
    return result;
}

} // namespace openfg::plugin
