/* SPDX-License-Identifier: MIT */

// Dependency-free checks for plugin manifests/discovery and plugin config keys.

#include "config/config.hpp"
#include "plugin/plugin_registry.hpp"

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

    void writeFile(const std::filesystem::path& path, const std::string& text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::trunc);
        file << text;
    }

    std::string manifest(
        const std::string& id,
        const std::string& kind,
        const std::string& library,
        const std::string& extra = {}
    ) {
        return "{\n"
            "  \"format\": \"openfg-plugin\",\n"
            "  \"manifest_version\": 1,\n"
            "  \"id\": \"" + id + "\",\n"
            "  \"name\": \"Demo " + kind + "\",\n"
            "  \"plugin_version\": \"1.2.3\",\n"
            "  \"kind\": \"" + kind + "\",\n"
            "  \"abi\": 1,\n"
            "  \"license\": \"MIT\",\n"
            "  \"description\": \"test plugin\",\n"
            "  \"library\": \"" + library + "\"" + extra + "\n"
            "}\n";
    }

} // namespace

int main() {
    using namespace openfg::plugin;
    const auto root = std::filesystem::temp_directory_path() /
        ("openfg-plugin-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);

    const auto upscalerDir = root / "upscalers" / "demo.upscaler";
    writeFile(upscalerDir / "libdemo.so", "not really an elf");
    writeFile(upscalerDir / "openfg-plugin.json",
        manifest("demo.upscaler", "upscaler", "libdemo.so",
            ",\n  \"scale\": 2"));

    const auto generatorDir = root / "generators" / "demo.generator";
    writeFile(generatorDir / "libdemo-generator.so", "not really an elf");
    writeFile(generatorDir / "openfg-plugin.json",
        manifest("demo.generator", "generator", "libdemo-generator.so",
            ",\n  \"hdr\": true"));

    const auto wrongKind = root / "generators" / "wrong-kind";
    writeFile(wrongKind / "libwrong.so", "x");
    writeFile(wrongKind / "openfg-plugin.json",
        manifest("wrong-kind", "upscaler", "libwrong.so"));

    const auto badId = root / "upscalers" / "other";
    writeFile(badId / "libbad.so", "x");
    writeFile(badId / "openfg-plugin.json",
        manifest("mismatch", "upscaler", "libbad.so"));

    const auto traversal = root / "upscalers" / "traversal";
    writeFile(traversal / "libbad.so", "x");
    writeFile(traversal / "openfg-plugin.json",
        manifest("traversal", "upscaler", "../libbad.so"));

    const char* oldPlugins = std::getenv("OPENFG_PLUGINS_DIR");
    const std::string saved = oldPlugins ? oldPlugins : "";
    setenv("OPENFG_PLUGINS_DIR", root.c_str(), 1);

    Info info;
    std::string error;
    expect(findPlugin(Kind::Upscaler, "demo.upscaler", info, error),
        "installed upscaler plugin is found");
    expect(info.id == "demo.upscaler" && info.kind == Kind::Upscaler &&
        info.scale == 2 && info.version == "1.2.3" &&
        info.library.filename() == "libdemo.so",
        "upscaler manifest fields parsed");
    expect(!findPlugin(Kind::Generator, "wrong-kind", info, error) &&
        error.find("expected a generator") != std::string::npos,
        "wrong plugin kind is rejected");
    expect(!findPlugin(Kind::Upscaler, "../demo.upscaler", info, error) &&
        error.find("invalid plugin id") != std::string::npos,
        "unsafe plugin id is rejected");
    expect(!findPlugin(Kind::Upscaler, "missing", info, error) &&
        error.find("is not installed") != std::string::npos,
        "missing plugin reports install path");

    std::vector<std::string> errors;
    const auto upscalers = listPlugins(Kind::Upscaler, &errors);
    expect(upscalers.size() == 1 && upscalers[0].id == "demo.upscaler",
        "only valid upscaler plugins are listed");
    expect(errors.size() == 2, "invalid plugin manifests are reported");
    const auto generators = listPlugins(Kind::Generator);
    expect(generators.size() == 1 && generators[0].id == "demo.generator" &&
        generators[0].hdr,
        "generator plugin list and hdr flag parsed");

    const auto validConfig = openfg::config::parse(
        "[openfg]\n"
        "generator = \"plugin:demo.generator\"\n"
        "\n[scaler]\n"
        "neural_enabled = true\n"
        "filter = \"plugin:demo.upscaler\"\n"
        "model = \"/tmp/demo.onnx\"\n",
        "plugin-valid.toml");
    expect(validConfig.error.empty(),
        "plugin generator and upscaler filters validate");

    const auto badConfig = openfg::config::parse(
        "[openfg]\ngenerator = \"plugin:../bad\"\n", "plugin-bad-gen.toml");
    expect(!badConfig.error.empty(),
        "invalid plugin generator id is rejected");

    const auto badFilter = openfg::config::parse(
        "[scaler]\nfilter = \"plugin:../bad\"\n", "plugin-bad-filter.toml");
    expect(!badFilter.error.empty(),
        "invalid plugin scaler filter id is rejected");

    if (oldPlugins)
        setenv("OPENFG_PLUGINS_DIR", saved.c_str(), 1);
    else
        unsetenv("OPENFG_PLUGINS_DIR");
    std::filesystem::remove_all(root);

    if (failures == 0)
        std::printf("plugin checks passed\n");
    return failures == 0 ? 0 : 1;
}
