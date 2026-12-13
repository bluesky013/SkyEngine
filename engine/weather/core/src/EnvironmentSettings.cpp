//
// Created on 2026/11/10.
//
#include <weather/EnvironmentSettings.h>

#include <cmath>

namespace sky::weather {
    bool UsesWeather(const EnvironmentSettings &settings)
    {
        const auto &binding = settings.weather;
        return settings.enabled && (binding.cloudCoverage || binding.cloudWind || binding.fogExtinction || binding.simulationClock ||
                                    (settings.celestial.enabled && settings.celestial.weatherClock));
    }
    std::optional<std::string> ValidateEnvironmentValues(const EnvironmentValues &v)
    {
        const auto range       = [](float v, float low, float high) { return std::isfinite(v) && v >= low && v <= high; };
        const auto vectorRange = [&](const Vector3 &v, float low, float high) {
            return range(v.x, low, high) && range(v.y, low, high) && range(v.z, low, high);
        };
        if (auto error = ValidatePhysicalEnvironment(v.physical))
            return error->message;
        if (!vectorRange(v.sky.horizon, 0.f, EnvironmentLimits::MAX_LEGACY_COLOR) ||
            !vectorRange(v.sky.zenith, 0.f, EnvironmentLimits::MAX_LEGACY_COLOR) ||
            !vectorRange(v.sky.ground, 0.f, EnvironmentLimits::MAX_LEGACY_COLOR) ||
            !vectorRange(v.fog.color, 0.f, EnvironmentLimits::MAX_LEGACY_COLOR) ||
            !vectorRange(v.clouds.color, 0.f, EnvironmentLimits::MAX_LEGACY_COLOR))
            return "Environment colors must be finite and in [0, 1000]";
        if (v.physical.steps && (!vectorRange(v.fog.color, 0.f, 1.f) || !vectorRange(v.clouds.color, 0.f, 1.f)))
            return "Physical fog and cloud scattering tints must be in [0, 1]";
        if (!range(v.fog.extinction, 0.f, WeatherStateLimits::MAX_EXTINCTION) ||
            !range(v.fog.baseHeight, -EnvironmentLimits::MAX_ABSOLUTE_HEIGHT, EnvironmentLimits::MAX_ABSOLUTE_HEIGHT) ||
            !range(v.fog.scaleHeight, EnvironmentLimits::MIN_FOG_SCALE_HEIGHT, EnvironmentLimits::MAX_FOG_SCALE_HEIGHT) ||
            !range(v.fog.maxDistance, EnvironmentLimits::MIN_FOG_DISTANCE, EnvironmentLimits::MAX_FOG_DISTANCE) ||
            !range(v.fog.directionalExponent, EnvironmentLimits::MIN_FOG_DIRECTIONAL_EXPONENT, EnvironmentLimits::MAX_FOG_DIRECTIONAL_EXPONENT) ||
            !range(v.fog.directionalStartDistance, 0.f, EnvironmentLimits::MAX_FOG_DISTANCE))
            return "Environment height fog parameters are invalid";
        if (!range(v.clouds.coverage, 0.f, 1.f) ||
            !range(v.clouds.height, -EnvironmentLimits::MAX_ABSOLUTE_HEIGHT, EnvironmentLimits::MAX_ABSOLUTE_HEIGHT) ||
            !range(v.clouds.scale, EnvironmentLimits::MIN_CLOUD_SCALE, EnvironmentLimits::MAX_CLOUD_SCALE) ||
            !range(v.clouds.edge, EnvironmentLimits::MIN_CLOUD_EDGE, 1.f) ||
            !vectorRange(v.clouds.wind, -WeatherStateLimits::MAX_WIND_COMPONENT, WeatherStateLimits::MAX_WIND_COMPONENT))
            return "Environment cloud layer parameters are invalid";
        return {};
    }

    std::optional<std::string> ValidateEnvironment(const EnvironmentSettings &settings)
    {
        if (auto error = ValidateCelestial(settings.celestial))
            return error->message;
        return ValidateEnvironmentValues(settings.values);
    }
} // namespace sky::weather
