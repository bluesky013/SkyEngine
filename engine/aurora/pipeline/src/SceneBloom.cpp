#include <aurora/pipeline/SceneBloom.h>
#include <cmath>
#include <cstdint>

namespace sky::aurora {
    namespace {
        bool ValidThreshold(float value)
        {
            return std::isfinite(value) && value >= 0.f && value <= 64.f;
        }
        bool ValidUnit(float value)
        {
            return std::isfinite(value) && value >= 0.f && value <= 1.f;
        }
        bool ValidIntensity(float value)
        {
            return std::isfinite(value) && value >= 0.f && value <= 8.f;
        }
        bool ValidScatter(float value)
        {
            return std::isfinite(value) && value >= 0.05f && value <= 0.95f;
        }
        bool ValidClamp(float value)
        {
            return std::isfinite(value) && value >= 0.f && value <= 1024.f;
        }
        bool ValidTint(const Vector3 &value)
        {
            for (uint32_t channel = 0; channel < 3; ++channel)
                if (!std::isfinite(value[channel]) || value[channel] < 0.f || value[channel] > 4.f)
                    return false;
            return true;
        }
    } // namespace

    bool SceneBloomSettings::SetEnabled(bool value)
    {
        enabled = value;
        return true;
    }

    bool SceneBloomSettings::SetThreshold(float value)
    {
        if (!ValidThreshold(value))
            return false;
        threshold = value;
        return true;
    }

    bool SceneBloomSettings::SetSoftKnee(float value)
    {
        if (!ValidUnit(value))
            return false;
        softKnee = value;
        return true;
    }

    bool SceneBloomSettings::SetIntensity(float value)
    {
        if (!ValidIntensity(value))
            return false;
        intensity = value;
        return true;
    }

    bool SceneBloomSettings::SetScatter(float value)
    {
        if (!ValidScatter(value))
            return false;
        scatter = value;
        return true;
    }

    bool SceneBloomSettings::SetClamp(float value)
    {
        if (!ValidClamp(value))
            return false;
        clamp = value;
        return true;
    }

    bool SceneBloomSettings::SetAnamorphicRatio(float value)
    {
        if (!ValidUnit(value))
            return false;
        anamorphicRatio = value;
        return true;
    }

    bool SceneBloomSettings::SetAnamorphicTint(const Vector3 &value)
    {
        if (!ValidTint(value))
            return false;
        anamorphicTint = value;
        return true;
    }

    std::optional<RendererError> ValidateSceneBloom(const SceneBloomSettings &settings)
    {
        if (!ValidThreshold(settings.threshold))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Bloom threshold must be finite and in [0, 64]"};
        if (!ValidUnit(settings.softKnee))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Bloom soft knee must be finite and in [0, 1]"};
        if (!ValidIntensity(settings.intensity))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Bloom intensity must be finite and in [0, 8]"};
        if (!ValidScatter(settings.scatter))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Bloom scatter must be finite and in [0.05, 0.95]"};
        if (!ValidClamp(settings.clamp))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Bloom clamp must be finite and in [0, 1024]"};
        if (!ValidUnit(settings.anamorphicRatio))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Bloom anamorphic ratio must be finite and in [0, 1]"};
        if (!ValidTint(settings.anamorphicTint))
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Bloom anamorphic tint channels must be finite and in [0, 4]"};
        return {};
    }
} // namespace sky::aurora
