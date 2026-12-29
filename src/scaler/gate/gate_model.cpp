/* SPDX-License-Identifier: MIT */

#include "gate_model.hpp"

#include "gate_features.hpp"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

namespace openfg::scaler {
namespace {

class JsonParser {
public:
    explicit JsonParser(std::string_view text)
        : text_{text}
    {
    }

    bool parseGate(GateModel& model, std::string& error)
    {
        skipSpace();
        if (!take('{')) {
            error = "gate JSON must be an object";
            return false;
        }
        std::vector<std::string> names;
        bool haveNames = false;
        bool haveMean = false;
        bool haveScale = false;
        bool haveCoef = false;
        bool haveIntercept = false;
        skipSpace();
        if (take('}')) {
            error = "empty gate JSON";
            return false;
        }
        while (true) {
            skipSpace();
            std::string key;
            if (!parseString(key)) {
                error = "expected a gate JSON key at " +
                    std::to_string(offset_);
                return false;
            }
            skipSpace();
            if (!take(':')) {
                error = "expected ':' after key " + key;
                return false;
            }
            skipSpace();
            if (key == "name") {
                if (!parseString(model.name)) {
                    error = "invalid gate name";
                    return false;
                }
            } else if (key == "feature_names") {
                if (!parseStringArray(names)) {
                    error = "invalid feature_names array";
                    return false;
                }
                haveNames = true;
            } else if (key == "scaler_mean") {
                if (!parseNumberArrayInto(model.mean, 31)) {
                    error = "scaler_mean must contain 31 numbers";
                    return false;
                }
                haveMean = true;
            } else if (key == "scaler_scale") {
                if (!parseNumberArrayInto(model.scale, 31)) {
                    error = "scaler_scale must contain 31 numbers";
                    return false;
                }
                haveScale = true;
            } else if (key == "coef") {
                if (!parseNumberArrayInto(model.coef, 31)) {
                    error = "coef must contain 31 numbers";
                    return false;
                }
                haveCoef = true;
            } else if (key == "intercept") {
                if (!parseFloat(model.intercept)) {
                    error = "invalid intercept";
                    return false;
                }
                haveIntercept = true;
            } else if (key == "min_score") {
                if (!parseFloat(model.minScore) ||
                    !std::isfinite(model.minScore) ||
                    model.minScore < 0.0F || model.minScore > 1.0F) {
                    error = "invalid gate min_score (expected 0..1)";
                    return false;
                }
                model.hasMinScore = true;
            } else if (key == "scale") {
                float value = 0.0F;
                if (!parseFloat(value) || !std::isfinite(value) ||
                    value != std::floor(value) || value < 2.0F ||
                    value > 4.0F) {
                    error = "invalid gate scale (expected 2, 3 or 4)";
                    return false;
                }
                model.outputScale = static_cast<uint32_t>(value);
                model.hasOutputScale = true;
            } else if (key == "ood") {
                if (!parseOod(model, error))
                    return false;
            } else if (!skipValue()) {
                error = "invalid value for key " + key;
                return false;
            }
            skipSpace();
            if (take(',')) {
                continue;
            }
            if (take('}')) {
                break;
            }
            error = "expected ',' or '}' at " + std::to_string(offset_);
            return false;
        }
        if (!haveNames || names.size() != 31) {
            error = "feature_names must list exactly 31 features";
            return false;
        }
        if (!haveMean || !haveScale || !haveCoef || !haveIntercept) {
            error =
                "gate JSON needs scaler_mean, scaler_scale, coef, intercept";
            return false;
        }
        if (!std::isfinite(model.intercept)) {
            error = "non-finite gate intercept";
            return false;
        }
        for (size_t index = 0; index < 31; ++index) {
            if (!(model.scale[index] > 0.0F) ||
                !std::isfinite(model.scale[index]) ||
                !std::isfinite(model.mean[index]) ||
                !std::isfinite(model.coef[index])) {
                error = "non-finite or non-positive gate parameters";
                return false;
            }
            uint32_t canonical = 31;
            for (size_t candidate = 0;
                 candidate < kGateFeatureNames.size(); ++candidate) {
                if (names[index] == kGateFeatureNames[candidate]) {
                    canonical = static_cast<uint32_t>(candidate);
                    break;
                }
            }
            if (canonical == 31) {
                error = "unknown gate feature " + names[index];
                return false;
            }
            model.featureIndex[index] = canonical;
        }
        model.valid = true;
        return true;
    }

    bool parseOod(GateModel& model, std::string& error)
    {
        skipSpace();
        if (!take('{')) {
            error = "gate ood must be an object";
            return false;
        }
        std::vector<std::string> names;
        bool haveNames = false;
        bool haveMean = false;
        bool haveScale = false;
        bool havePrecision = false;
        bool haveThreshold = false;
        skipSpace();
        if (take('}')) {
            error = "empty gate ood object";
            return false;
        }
        while (true) {
            skipSpace();
            std::string key;
            if (!parseString(key)) {
                error = "expected a gate ood key";
                return false;
            }
            skipSpace();
            if (!take(':')) {
                error = "expected ':' after gate ood key " + key;
                return false;
            }
            skipSpace();
            if (key == "feature_names") {
                if (!parseStringArray(names)) {
                    error = "invalid gate ood feature_names";
                    return false;
                }
                haveNames = true;
            } else if (key == "mean") {
                if (!parseFloatArray(model.oodMean)) {
                    error = "invalid gate ood mean";
                    return false;
                }
                haveMean = true;
            } else if (key == "scale") {
                if (!parseFloatArray(model.oodScale)) {
                    error = "invalid gate ood scale";
                    return false;
                }
                haveScale = true;
            } else if (key == "precision") {
                if (!haveNames ||
                    !parseFloatMatrix(model.oodPrecision, names.size())) {
                    error = "invalid gate ood precision";
                    return false;
                }
                havePrecision = true;
            } else if (key == "frame_threshold") {
                if (!parseFloat(model.oodFrameThreshold)) {
                    error = "invalid gate ood frame_threshold";
                    return false;
                }
                haveThreshold = true;
            } else if (!skipValue()) {
                error = "invalid gate ood value for " + key;
                return false;
            }
            skipSpace();
            if (take(',')) {
                continue;
            }
            if (take('}')) {
                break;
            }
            error = "expected ',' or '}' in gate ood object";
            return false;
        }
        if (!haveNames || names.empty() || !haveMean || !haveScale ||
            !havePrecision || !haveThreshold) {
            error = "gate ood needs feature_names, mean, scale, precision "
                "and frame_threshold";
            return false;
        }
        const size_t count = names.size();
        if (count > 31 || model.oodMean.size() != count ||
            model.oodScale.size() != count ||
            model.oodPrecision.size() != count * count) {
            error = "gate ood arrays must match feature_names";
            return false;
        }
        if (!std::isfinite(model.oodFrameThreshold) ||
            model.oodFrameThreshold < 0.0F) {
            error = "invalid gate ood frame_threshold";
            return false;
        }
        model.oodFeatureIndex.clear();
        for (const auto& name : names) {
            uint32_t canonical = 31;
            for (size_t candidate = 0;
                 candidate < kGateFeatureNames.size(); ++candidate) {
                if (name == kGateFeatureNames[candidate]) {
                    canonical = static_cast<uint32_t>(candidate);
                    break;
                }
            }
            if (canonical == 31) {
                error = "unknown gate ood feature " + name;
                return false;
            }
            for (const uint32_t existing : model.oodFeatureIndex) {
                if (existing == canonical) {
                    error = "duplicate gate ood feature " + name;
                    return false;
                }
            }
            model.oodFeatureIndex.push_back(canonical);
        }
        for (size_t i = 0; i < count; ++i) {
            if (!(model.oodScale[i] > 0.0F) ||
                !std::isfinite(model.oodScale[i]) ||
                !std::isfinite(model.oodMean[i])) {
                error = "invalid gate ood scaling/mean";
                return false;
            }
        }
        for (const float value : model.oodPrecision) {
            if (!std::isfinite(value)) {
                error = "non-finite gate ood precision";
                return false;
            }
        }
        model.hasOod = true;
        return true;
    }

    bool parseFrameGate(FrameGateModel& model, std::string& error)
    {
        skipSpace();
        if (!take('{')) {
            error = "frame gate JSON must be an object";
            return false;
        }
        bool haveNames = false;
        bool haveMean = false;
        bool haveScale = false;
        bool haveCoef = false;
        bool haveIntercept = false;
        skipSpace();
        if (take('}')) {
            error = "empty frame gate JSON";
            return false;
        }
        while (true) {
            skipSpace();
            std::string key;
            if (!parseString(key)) {
                error = "expected a frame gate JSON key";
                return false;
            }
            skipSpace();
            if (!take(':')) {
                error = "expected ':' after frame gate key " + key;
                return false;
            }
            skipSpace();
            if (key == "name") {
                if (!parseString(model.name)) {
                    error = "invalid frame gate name";
                    return false;
                }
            } else if (key == "feature_names") {
                if (!parseStringArray(model.featureNames)) {
                    error = "invalid frame gate feature_names";
                    return false;
                }
                haveNames = true;
            } else if (key == "scaler_mean") {
                if (!parseFloatArray(model.mean)) {
                    error = "invalid frame gate scaler_mean";
                    return false;
                }
                haveMean = true;
            } else if (key == "scaler_scale") {
                if (!parseFloatArray(model.scale)) {
                    error = "invalid frame gate scaler_scale";
                    return false;
                }
                haveScale = true;
            } else if (key == "coef") {
                if (!parseFloatArray(model.coef)) {
                    error = "invalid frame gate coef";
                    return false;
                }
                haveCoef = true;
            } else if (key == "intercept") {
                if (!parseFloat(model.intercept)) {
                    error = "invalid frame gate intercept";
                    return false;
                }
                haveIntercept = true;
            } else if (key == "threshold") {
                if (!parseFloat(model.threshold)) {
                    error = "invalid frame gate threshold";
                    return false;
                }
            } else if (!skipValue()) {
                error = "invalid frame gate value for " + key;
                return false;
            }
            skipSpace();
            if (take(',')) {
                continue;
            }
            if (take('}')) {
                break;
            }
            error = "expected ',' or '}' in frame gate JSON";
            return false;
        }
        if (!haveNames || model.featureNames.empty() ||
            !haveMean || !haveScale || !haveCoef || !haveIntercept) {
            error = "frame gate needs feature_names, scaler_mean, "
                "scaler_scale, coef and intercept";
            return false;
        }
        const size_t count = model.featureNames.size();
        if (model.mean.size() != count || model.scale.size() != count ||
            model.coef.size() != count) {
            error = "frame gate arrays must match feature_names";
            return false;
        }
        if (!std::isfinite(model.intercept) ||
            !std::isfinite(model.threshold)) {
            error = "non-finite frame gate parameter";
            return false;
        }
        if (model.threshold < 0.0F || model.threshold > 1.0F) {
            error = "frame gate threshold must be 0..1";
            return false;
        }
        for (size_t i = 0; i < count; ++i) {
            if (!(model.scale[i] > 0.0F) || !std::isfinite(model.scale[i]) ||
                !std::isfinite(model.mean[i]) ||
                !std::isfinite(model.coef[i])) {
                error = "invalid frame gate scaling/coefficient";
                return false;
            }
        }
        model.valid = true;
        return true;
    }

private:
    void skipSpace()
    {
        while (offset_ < text_.size()) {
            const char c = text_[offset_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
                ++offset_;
            else
                break;
        }
    }

    bool take(char c)
    {
        if (offset_ < text_.size() && text_[offset_] == c) {
            ++offset_;
            return true;
        }
        return false;
    }

    bool literal(std::string_view word)
    {
        if (text_.substr(offset_, word.size()) != word)
            return false;
        offset_ += word.size();
        return true;
    }

    bool parseString(std::string& out)
    {
        skipSpace();
        if (!take('"'))
            return false;
        out.clear();
        while (offset_ < text_.size()) {
            const char c = text_[offset_++];
            if (c == '"')
                return true;
            if (static_cast<unsigned char>(c) < 0x20)
                return false;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (offset_ >= text_.size())
                return false;
            const char escaped = text_[offset_++];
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
                if (offset_ + 4 > text_.size())
                    return false;
                unsigned value = 0;
                for (int i = 0; i < 4; ++i) {
                    const char hex = text_[offset_++];
                    value <<= 4;
                    if (hex >= '0' && hex <= '9')
                        value |= static_cast<unsigned>(hex - '0');
                    else if (hex >= 'a' && hex <= 'f')
                        value |= static_cast<unsigned>(hex - 'a' + 10);
                    else if (hex >= 'A' && hex <= 'F')
                        value |= static_cast<unsigned>(hex - 'A' + 10);
                    else
                        return false;
                }
                if (value < 0x80)
                    out.push_back(static_cast<char>(value));
                else
                    out.push_back('?');
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    bool parseFloat(float& out)
    {
        skipSpace();
        const char* begin = text_.data() + offset_;
        char* end = nullptr;
        const float value = std::strtof(begin, &end);
        if (end == begin)
            return false;
        offset_ = static_cast<size_t>(end - text_.data());
        out = value;
        return true;
    }

    bool parseStringArray(std::vector<std::string>& out)
    {
        skipSpace();
        if (!take('['))
            return false;
        out.clear();
        skipSpace();
        if (take(']'))
            return true;
        while (true) {
            std::string value;
            if (!parseString(value))
                return false;
            out.push_back(std::move(value));
            skipSpace();
            if (take(','))
                continue;
            return take(']');
        }
    }

    bool parseFloatArray(std::vector<float>& out)
    {
        skipSpace();
        if (!take('['))
            return false;
        out.clear();
        skipSpace();
        if (take(']'))
            return true;
        while (true) {
            float value = 0.0F;
            if (!parseFloat(value))
                return false;
            out.push_back(value);
            skipSpace();
            if (take(','))
                continue;
            return take(']');
        }
    }

    bool parseFloatMatrix(std::vector<float>& out, size_t dimension)
    {
        skipSpace();
        if (!take('['))
            return false;
        out.clear();
        skipSpace();
        if (take(']'))
            return false;
        while (true) {
            std::vector<float> row;
            if (!parseFloatArray(row) || row.size() != dimension)
                return false;
            out.insert(out.end(), row.begin(), row.end());
            skipSpace();
            if (take(','))
                continue;
            return take(']');
        }
    }

    bool parseNumberArrayInto(
        std::array<float, 31>& out,
        size_t expected
    )
    {
        skipSpace();
        if (!take('['))
            return false;
        size_t count = 0;
        skipSpace();
        if (take(']'))
            return false;
        while (true) {
            float value = 0.0F;
            if (!parseFloat(value) || count >= expected)
                return false;
            out[count++] = value;
            skipSpace();
            if (take(','))
                continue;
            if (!take(']'))
                return false;
            return count == expected;
        }
    }

    bool skipValue()
    {
        skipSpace();
        if (offset_ >= text_.size())
            return false;
        const char c = text_[offset_];
        if (c == '"') {
            std::string ignored;
            return parseString(ignored);
        }
        if (c == '{') {
            ++offset_;
            skipSpace();
            if (take('}'))
                return true;
            while (true) {
                std::string ignored;
                if (!parseString(ignored))
                    return false;
                skipSpace();
                if (!take(':') || !skipValue())
                    return false;
                skipSpace();
                if (take(','))
                    continue;
                return take('}');
            }
        }
        if (c == '[') {
            ++offset_;
            skipSpace();
            if (take(']'))
                return true;
            while (true) {
                if (!skipValue())
                    return false;
                skipSpace();
                if (take(','))
                    continue;
                return take(']');
            }
        }
        if (literal("true") || literal("false") || literal("null"))
            return true;
        float ignored = 0.0F;
        return parseFloat(ignored);
    }

    std::string_view text_;
    size_t offset_{0};
};

} // namespace

float GateModel::score(const float* features) const
{
    if (!valid || !features)
        return 0.0F;
    double logit = static_cast<double>(intercept);
    for (size_t index = 0; index < coef.size(); ++index) {
        const double value =
            static_cast<double>(features[featureIndex[index]]);
        logit += ((value - static_cast<double>(mean[index])) /
            static_cast<double>(scale[index])) *
            static_cast<double>(coef[index]);
    }
    if (logit >= 0.0) {
        const double e = std::exp(-logit);
        return static_cast<float>(1.0 / (1.0 + e));
    }
    const double e = std::exp(logit);
    return static_cast<float>(e / (1.0 + e));
}

float GateModel::oodDistance(const float* features) const
{
    if (!valid || !hasOod || !features || oodFeatureIndex.empty())
        return 0.0F;
    const size_t count = oodFeatureIndex.size();
    std::array<double, 31> z{};
    for (size_t i = 0; i < count; ++i) {
        z[i] = (static_cast<double>(features[oodFeatureIndex[i]]) -
            static_cast<double>(oodMean[i])) /
            static_cast<double>(oodScale[i]);
    }
    double squared = 0.0;
    for (size_t i = 0; i < count; ++i) {
        double row = 0.0;
        for (size_t j = 0; j < count; ++j)
            row += static_cast<double>(
                oodPrecision[i * count + j]) * z[j];
        squared += z[i] * row;
    }
    return static_cast<float>(std::sqrt(std::max(0.0, squared)));
}

GateModel loadGateModel(const std::string& path, std::string& error)
{
    GateModel model;
    std::ifstream file(path);
    if (!file) {
        error = "cannot open gate model " + path;
        return model;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (!file.good() && !file.eof()) {
        error = "cannot read gate model " + path;
        return model;
    }
    const std::string text = buffer.str();
    JsonParser parser(text);
    if (!parser.parseGate(model, error)) {
        model.valid = false;
        return model;
    }
    return model;
}

float FrameGateModel::score(const std::vector<float>& values) const
{
    if (!valid || values.size() != coef.size())
        return 0.0F;
    double logit = static_cast<double>(intercept);
    for (size_t i = 0; i < coef.size(); ++i) {
        logit += ((static_cast<double>(values[i]) -
            static_cast<double>(mean[i])) /
            static_cast<double>(scale[i])) *
            static_cast<double>(coef[i]);
    }
    if (logit >= 0.0) {
        const double e = std::exp(-logit);
        return static_cast<float>(1.0 / (1.0 + e));
    }
    const double e = std::exp(logit);
    return static_cast<float>(e / (1.0 + e));
}

FrameGateModel loadFrameGateModel(
    const std::string& path,
    std::string& error
)
{
    FrameGateModel model;
    std::ifstream file(path);
    if (!file) {
        error = "cannot open frame gate model " + path;
        return model;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (!file.good() && !file.eof()) {
        error = "cannot read frame gate model " + path;
        return model;
    }
    const std::string text = buffer.str();
    JsonParser parser(text);
    if (!parser.parseFrameGate(model, error)) {
        model.valid = false;
        return model;
    }
    return model;
}

} // namespace openfg::scaler
