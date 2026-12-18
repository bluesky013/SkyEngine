//
// Created on 2026/12/06.
//

#include <aurora/pipeline/SceneTsaa.h>

namespace sky::aurora {
    std::optional<RendererError> ValidateSceneTsaa(const SceneTsaaSettings &settings)
    {
        if (!settings.IsValid())
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Invalid TSAA mode, debug view or filter settings"};
        return {};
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
