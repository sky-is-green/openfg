/* SPDX-License-Identifier: MIT */

// Dependency-free checks for the portable gate model and tile selector.

#include "scaler/gate/gate_features.hpp"
#include "scaler/gate/gate_model.hpp"
#include "scaler/gate/gate_selector.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

int failures = 0;

void expect(bool condition, const char* message)
{
    if (condition)
        return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    failures++;
}

std::filesystem::path tempPath(const char* name)
{
    return std::filesystem::temp_directory_path() /
        (std::string("openfg-") + std::to_string(::getpid()) + "-" + name);
}

std::string makeGateJson(
    const std::vector<std::string>& names,
    const std::vector<float>& mean,
    const std::vector<float>& scale,
    const std::vector<float>& coef,
    float intercept,
    const char* prefixExtra = ""
)
{
    std::ostringstream out;
    out << std::setprecision(9);
    out << "{\n\"name\": \"unit-gate\",\n" << prefixExtra;
    out << "\"feature_names\": [";
    for (size_t i = 0; i < names.size(); ++i)
        out << (i ? "," : "") << "\"" << names[i] << "\"";
    out << "],\n\"scaler_mean\": [";
    for (size_t i = 0; i < mean.size(); ++i)
        out << (i ? "," : "") << mean[i];
    out << "],\n\"scaler_scale\": [";
    for (size_t i = 0; i < scale.size(); ++i)
        out << (i ? "," : "") << scale[i];
    out << "],\n\"coef\": [";
    for (size_t i = 0; i < coef.size(); ++i)
        out << (i ? "," : "") << coef[i];
    out << "],\n\"intercept\": " << intercept << ",\n";
    out << "\"target_quantile\": 0.0,\n\"score\": \"unit\"\n}\n";
    return out.str();
}

void writeFile(const std::filesystem::path& path, const std::string& text)
{
    std::ofstream file(path, std::ios::trunc);
    file << text;
}

void testModel()
{
    using namespace openfg::scaler;
    expect(kGateFeatureNames.size() == 31, "31 canonical features");
    std::set<std::string> unique(
        kGateFeatureNames.begin(), kGateFeatureNames.end());
    expect(unique.size() == 31, "canonical features are unique");

    std::vector<std::string> names(kGateFeatureNames.begin(),
        kGateFeatureNames.end());
    std::vector<float> mean(31), scale(31), coef(31);
    std::vector<float> features(31);
    for (size_t i = 0; i < 31; ++i) {
        mean[i] = static_cast<float>(i) * 0.25F;
        scale[i] = 1.0F + static_cast<float>(i % 7) * 0.5F;
        coef[i] = static_cast<float>(static_cast<int>(i % 5) - 2) * 0.125F;
        features[i] = static_cast<float>(i) * 0.125F - 0.5F;
    }
    const float intercept = 0.5F;

    const auto path = tempPath("gate-unit.json");
    writeFile(path, makeGateJson(names, mean, scale, coef, intercept));
    std::string error;
    const GateModel model = loadGateModel(path.string(), error);
    expect(model.valid, "synthetic gate JSON loads");

    double logit = intercept;
    for (size_t i = 0; i < 31; ++i) {
        logit += (static_cast<double>(features[i]) - mean[i]) / scale[i] *
            coef[i];
    }
    const double expected = 1.0 / (1.0 + std::exp(-logit));
    const float actual = model.score(features.data());
    expect(std::fabs(actual - expected) < 2e-6,
        "gate score matches double reference");

    // Reorder every array consistently and confirm name-based mapping.
    std::vector<std::string> reversedNames(names.rbegin(), names.rend());
    std::vector<float> reversedMean(mean.rbegin(), mean.rend());
    std::vector<float> reversedScale(scale.rbegin(), scale.rend());
    std::vector<float> reversedCoef(coef.rbegin(), coef.rend());
    writeFile(path, makeGateJson(reversedNames, reversedMean,
        reversedScale, reversedCoef, intercept));
    const GateModel reordered = loadGateModel(path.string(), error);
    expect(reordered.valid, "reordered gate JSON loads");
    if (reordered.valid)
        expect(std::fabs(reordered.score(features.data()) - expected) < 2e-6,
            "name mapping makes reordered gate equivalent");

    // Invalid cases.
    std::vector<std::string> badNames = names;
    badNames[0] = "not_a_feature";
    writeFile(path, makeGateJson(badNames, mean, scale, coef, intercept));
    expect(!loadGateModel(path.string(), error).valid,
        "unknown feature name is rejected");

    std::vector<float> badScale = scale;
    badScale[3] = 0.0F;
    writeFile(path, makeGateJson(names, mean, badScale, coef, intercept));
    expect(!loadGateModel(path.string(), error).valid,
        "non-positive scaler scale is rejected");

    writeFile(path, "[]");
    expect(!loadGateModel(path.string(), error).valid,
        "non-object JSON is rejected");
    std::filesystem::remove(path);
}

void testSelector()
{
    using namespace openfg::scaler;

    // Budget counts for the 720p tile layout.
    {
        GateSelectorConfig config;
        config.smoothingWindow = 1;
        config.minScore = 0.0F;
        config.hysteresis = 0.0F;
        GateSelector selector(config);
        std::vector<float> scores(60);
        for (size_t i = 0; i < scores.size(); ++i)
            scores[i] = static_cast<float>(i) / 60.0F;
        config.budget = 0.40F;
        selector = GateSelector(config);
        auto selected = selector.select(scores);
        expect(selected.size() == 24, "40% of 60 tiles selects 24");
        expect(selected.front() == 59, "top score selected first");
        config.budget = 0.25F;
        selector = GateSelector(config);
        expect(selector.select(scores).size() == 15, "25% selects 15");
        config.budget = 0.50F;
        selector = GateSelector(config);
        expect(selector.select(scores).size() == 30, "50% selects 30");
        config.budget = 0.10F;
        selector = GateSelector(config);
        expect(selector.select(scores).size() == 6, "10% selects 6");
    }

    // Low-confidence fallback: no tile clears minScore.
    {
        GateSelectorConfig config;
        config.budget = 0.40F;
        config.minScore = 0.5F;
        config.smoothingWindow = 1;
        GateSelector selector(config);
        const auto selected = selector.select({0.1F, 0.2F, 0.3F, 0.4F, 0.49F});
        expect(selected.empty(), "minScore rejects low-confidence tiles");
    }

    // Causal smoothing keeps the previous leader for one frame.
    {
        GateSelectorConfig config;
        config.budget = 0.2F;
        config.smoothingWindow = 2;
        config.minScore = 0.0F;
        config.hysteresis = 0.0F;
        config.sceneCutThreshold = 1.0F;
        GateSelector selector(config);
        auto selected = selector.select({0.9F, 0.1F, 0.1F, 0.1F, 0.1F});
        expect(selected.size() == 1 && selected[0] == 0,
            "smoothed frame 1 selects tile 0");
        selected = selector.select({0.1F, 0.8F, 0.1F, 0.1F, 0.1F});
        expect(selected.size() == 1 && selected[0] == 0,
            "2-frame smoothing keeps tile 0 on a one-frame swap");
        selected = selector.select({0.1F, 0.8F, 0.1F, 0.1F, 0.1F});
        expect(selected.size() == 1 && selected[0] == 1,
            "smoothing follows the sustained new leader");
    }

    // Scene cut resets the history and the smoothed state.
    {
        GateSelectorConfig config;
        config.budget = 0.2F;
        config.smoothingWindow = 3;
        config.minScore = 0.0F;
        config.hysteresis = 0.0F;
        config.sceneCutThreshold = 0.5F;
        GateSelector selector(config);
        selector.select({0.9F, 0.1F, 0.1F});
        auto selected = selector.select({0.1F, 0.9F, 0.1F}, true);
        expect(selector.lastSceneCut(), "forced scene cut is reported");
        expect(selected.size() == 1 && selected[0] == 1,
            "scene cut drops the previous frame's smoothing");
        // A large implicit score jump also triggers a reset.
        selected = selector.select({0.9F, 0.05F, 0.05F});
        expect(selector.lastSceneCut(), "implicit large jump is a scene cut");
        expect(selected.size() == 1 && selected[0] == 0,
            "implicit scene cut selects the current leader");
    }

    // Hysteresis reduces selection churn on a small score swap.
    {
        GateSelectorConfig config;
        config.budget = 0.5F;
        config.smoothingWindow = 1;
        config.minScore = 0.0F;
        config.hysteresis = 0.0F;
        config.sceneCutThreshold = 1.0F;
        GateSelector noHysteresis(config);
        noHysteresis.select({0.60F, 0.55F});
        auto selected = noHysteresis.select({0.59F, 0.61F});
        expect(selected.size() == 1 && selected[0] == 1,
            "without hysteresis a small swap changes the tile");

        config.hysteresis = 0.05F;
        GateSelector withHysteresis(config);
        withHysteresis.select({0.60F, 0.55F});
        selected = withHysteresis.select({0.59F, 0.61F});
        expect(selected.size() == 1 && selected[0] == 0,
            "hysteresis keeps the previous tile on a small swap");
    }
}

} // namespace

int main()
{
    testModel();
    testSelector();
    if (failures != 0) {
        std::fprintf(stderr, "%d gate test(s) failed\n", failures);
        return 1;
    }
    std::printf("gate unit tests passed\n");
    return 0;
}
