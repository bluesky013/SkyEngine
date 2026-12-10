//
// Created on 2026/12/06.
//

#include <aurora/pipeline/SceneTsaa.h>
#include <cmath>

namespace sky::aurora {
    std::optional<RendererError> ValidateSceneTsaa(const SceneTsaaSettings &settings)
    {
        if (settings.mode >= SceneTsaaMode::END || settings.debug >= SceneTsaaDebug::END || !std::isfinite(settings.historyWeight) ||
            settings.historyWeight < 0 || settings.historyWeight > .97f || !std::isfinite(settings.varianceGamma) || settings.varianceGamma < .5f ||
            settings.varianceGamma > 2.f || !std::isfinite(settings.sharpen) || settings.sharpen < 0 || settings.sharpen > 1.f)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid TSAA mode, debug view or filter settings"};
        return {};
    }

    bool SceneTsaaSettings::SetMode(SceneTsaaMode value)
    {
        if (value >= SceneTsaaMode::END)
            return false;
        mode = value;
        return true;
    }
    bool SceneTsaaSettings::SetDebug(SceneTsaaDebug value)
    {
        if (value >= SceneTsaaDebug::END)
            return false;
        debug = value;
        return true;
    }
    bool SceneTsaaSettings::SetHistoryWeight(float value)
    {
        if (!std::isfinite(value) || value < 0 || value > .97f)
            return false;
        historyWeight = value;
        return true;
    }
    bool SceneTsaaSettings::SetVarianceGamma(float value)
    {
        if (!std::isfinite(value) || value < .5f || value > 2.f)
            return false;
        varianceGamma = value;
        return true;
    }
    bool SceneTsaaSettings::SetSharpen(float value)
    {
        if (!std::isfinite(value) || value < 0 || value > 1.f)
            return false;
        sharpen = value;
        return true;
    }
    Vector2 SceneTsaaJitter(uint32_t phase)
    {
        const auto halton = [](uint32_t index, uint32_t base) {
            float value = 0, fraction = 1;
            while (index) {
                fraction /= static_cast<float>(base);
                value += fraction * static_cast<float>(index % base);
                index /= base;
            }
            return value - .5f;
        };
        const auto index = phase % 8 + 1;
        return {halton(index, 2), halton(index, 3)};
    }
    Matrix4 SceneTsaaProjection(const Matrix4 &projection, Vector2 jitter, Extent2D extent)
    {
        auto offset = RenderIdentityMatrix();
        if (extent.width && extent.height) {
            offset.v[12] = 2.f * jitter.x / static_cast<float>(extent.width);
            offset.v[13] = -2.f * jitter.y / static_cast<float>(extent.height);
        }
        return offset * projection;
    }
} // namespace sky::aurora
