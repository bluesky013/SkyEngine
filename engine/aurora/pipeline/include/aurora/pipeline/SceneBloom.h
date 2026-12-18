#pragma once

#include <aurora/renderer/RendererTypes.h>
#include <core/math/Vector3.h>
#include <optional>

namespace sky::aurora {
    struct SceneBloomSettings {
        bool    enabled         = false;
        float   threshold       = 1.0f;
        float   softKnee        = 0.5f;
        float   intensity       = 0.35f;
        float   scatter         = 0.68f;
        float   clamp           = 32.0f;
        float   anamorphicRatio = 0.0f;
        Vector3 anamorphicTint{1.0f, 0.92f, 0.82f};

        bool SetEnabled(bool value);
        bool SetThreshold(float value);
        bool SetSoftKnee(float value);
        bool SetIntensity(float value);
        bool SetScatter(float value);
        bool SetClamp(float value);
        bool SetAnamorphicRatio(float value);
        bool SetAnamorphicTint(const Vector3 &value);

        bool GetEnabled() const
        {
            return enabled;
        }
        float GetThreshold() const
        {
            return threshold;
        }
        float GetSoftKnee() const
        {
            return softKnee;
        }
        float GetIntensity() const
        {
            return intensity;
        }
        float GetScatter() const
        {
            return scatter;
        }
        float GetClamp() const
        {
            return clamp;
        }
        float GetAnamorphicRatio() const
        {
            return anamorphicRatio;
        }
        const Vector3 &GetAnamorphicTint() const
        {
            return anamorphicTint;
        }

        bool operator==(const SceneBloomSettings &) const = default;
    };

    std::optional<RendererError> ValidateSceneBloom(const SceneBloomSettings &settings);
} // namespace sky::aurora
