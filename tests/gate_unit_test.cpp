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
    const char* prefixExtra = "",
    const std::string& extraFields = ""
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
    out << "\"target_quantile\": 0.0,\n\"score\": \"unit\"";
    if (!extraFields.empty())
        out << ",\n" << extraFields;
    out << "\n}\n";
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
    expect(!model.hasOod, "no OOD model by default");

    // Optional Mahalanobis OOD model over a reordered feature subset.
    const std::string oodFields = R"("ood": {
      "feature_names": ["low_grad_mean", "low_luma_mean"],
      "mean": [0.0, 0.0],
      "scale": [1.0, 1.0],
      "precision": [[1.0, 0.0], [0.0, 1.0]],
      "frame_threshold": 4.0
    })";
    writeFile(path, makeGateJson(names, mean, scale, coef, intercept, "",
        oodFields));
    const GateModel oodModel = loadGateModel(path.string(), error);
    expect(oodModel.valid && oodModel.hasOod, "gate OOD JSON loads");
    if (oodModel.valid && oodModel.hasOod) {
        const float ood = oodModel.oodDistance(features.data());
        const float oodExpected = std::sqrt(
            features[0] * features[0] + features[4] * features[4]);
        expect(std::fabs(ood - oodExpected) < 1e-5F,
            "gate OOD distance uses named feature mapping");
        expect(std::fabs(oodModel.score(features.data()) - expected) < 2e-6,
            "OOD field does not change logistic score");
    }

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

    // Optional gate JSON min_score default floor.
    writeFile(path, makeGateJson(names, mean, scale, coef, intercept,
        "", "\"min_score\": 0.0"));
    error.clear();
    const GateModel minModel = loadGateModel(path.string(), error);
    expect(minModel.valid && minModel.hasMinScore &&
        std::fabs(minModel.minScore) < 1e-6F,
        "gate min_score 0.0 loads");
    writeFile(path, makeGateJson(names, mean, scale, coef, intercept,
        "", "\"min_score\": 1.5"));
    error.clear();
    expect(!loadGateModel(path.string(), error).valid,
        "gate rejects out-of-range min_score");
    writeFile(path, makeGateJson(names, mean, scale, coef, intercept,
        "", "\"scale\": 3"));
    error.clear();
    const GateModel scaleModel = loadGateModel(path.string(), error);
    expect(scaleModel.valid && scaleModel.hasOutputScale &&
        scaleModel.outputScale == 3, "gate scale 3 loads");
    expect(model.outputScale == 2 && !model.hasOutputScale,
        "legacy gate defaults to scale 2");
    writeFile(path, makeGateJson(names, mean, scale, coef, intercept,
        "", "\"scale\": 5"));
    error.clear();
    expect(!loadGateModel(path.string(), error).valid,
        "gate rejects out-of-range scale");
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

    // Motion gating excludes static tiles and treats the budget as a cap.
    {
        GateSelectorConfig config;
        config.budget = 0.40F;
        config.smoothingWindow = 1;
        config.minScore = 0.0F;
        config.hysteresis = 0.0F;
        config.sceneCutThreshold = 1.0F;
        config.motionMin = 0.01F;
        GateSelector selector(config);
        const std::vector<float> scores{0.9F, 0.8F, 0.7F, 0.6F, 0.5F};
        const std::vector<float> motion{0.0F, 0.02F, 0.005F, 0.03F, 0.0F};
        auto selected = selector.select(scores, false, &motion);
        expect(selected.size() == 2,
            "motion gate selects only moving tiles below budget");
        expect(selected.size() == 2 && selected[0] == 1 && selected[1] == 3,
            "motion gate keeps the highest-scoring moving tiles");
        const std::vector<float> still{0.0F, 0.0F, 0.005F, 0.009F, 0.0F};
        selected = selector.select(scores, false, &still);
        expect(selected.empty(),
            "motion gate falls back when no tile moves");
    }
}


void testFrameModel()
{
    using namespace openfg::scaler;
    const std::filesystem::path path = tempPath("frame-gate-unit.json");
    const std::string text = R"({
      "name": "unit-frame",
      "feature_names": ["q0_mean", "q0_std", "q0_p10", "q0_p50", "q0_p90", "q0_max"],
      "scaler_mean": [0.5, 0.1, 0.25, 0.5, 0.75, 0.9],
      "scaler_scale": [0.25, 0.1, 0.25, 0.25, 0.25, 0.1],
      "coef": [1.0, -0.5, 0.25, 0.0, -0.25, 0.5],
      "intercept": 0.25,
      "threshold": 0.6
    })";
    writeFile(path, text);
    std::string error;
    const FrameGateModel model = loadFrameGateModel(path.string(), error);
    expect(model.valid, "frame gate JSON loads");
    expect(model.featureNames.size() == 6, "frame gate has six features");
    expect(std::fabs(model.threshold - 0.6F) < 1e-6F,
        "frame gate threshold parsed");
    const std::vector<float> values{0.6F, 0.12F, 0.3F, 0.55F, 0.8F, 0.95F};
    double logit = 0.25;
    const double mean[] = {0.5, 0.1, 0.25, 0.5, 0.75, 0.9};
    const double scale[] = {0.25, 0.1, 0.25, 0.25, 0.25, 0.1};
    const double coef[] = {1.0, -0.5, 0.25, 0.0, -0.25, 0.5};
    for (size_t i = 0; i < 6; ++i)
        logit += (values[i] - mean[i]) / scale[i] * coef[i];
    const double expected = 1.0 / (1.0 + std::exp(-logit));
    expect(std::fabs(model.score(values) - expected) < 2e-6,
        "frame gate score matches double reference");
    expect(!loadFrameGateModel(path.string(), error).valid == false,
        "frame gate reloads");

    // Mismatched array sizes are rejected.
    writeFile(path, R"({"feature_names":["a","b"],"scaler_mean":[0,0],
      "scaler_scale":[1,1],"coef":[1],"intercept":0})");
    expect(!loadFrameGateModel(path.string(), error).valid,
        "frame gate array mismatch is rejected");
    // Out-of-range thresholds are rejected.
    writeFile(path, R"({"feature_names":["q0_mean"],"scaler_mean":[0],
      "scaler_scale":[1],"coef":[1],"intercept":0,"threshold":1.5})");
    expect(!loadFrameGateModel(path.string(), error).valid,
        "frame gate threshold out of range is rejected");
    std::filesystem::remove(path);
}

} // namespace

int main()
{
    testModel();
    testSelector();
    testFrameModel();
    if (failures != 0) {
        std::fprintf(stderr, "%d gate test(s) failed\n", failures);
        return 1;
    }
    std::printf("gate unit tests passed\n");
    return 0;
}
