//
// Created on 2026/11/10.
//
#pragma once

#include <optional>
#include <string>
#include <weather/Celestial.h>
#include <weather/PhysicalEnvironment.h>

namespace sky::weather {
    struct EnvironmentLimits {
        static constexpr float MAX_LEGACY_COLOR             = 1000.f;
        static constexpr float MAX_ABSOLUTE_HEIGHT          = 1.e6f;
        static constexpr float MIN_FOG_SCALE_HEIGHT         = 0.01f;
        static constexpr float MAX_FOG_SCALE_HEIGHT         = 1.e6f;
        static constexpr float MIN_FOG_DISTANCE             = 1.f;
        static constexpr float MAX_FOG_DISTANCE             = 1.e7f;
        static constexpr float MIN_FOG_DIRECTIONAL_EXPONENT = 0.01f;
        static constexpr float MAX_FOG_DIRECTIONAL_EXPONENT = 100.f;
        static constexpr float MIN_CLOUD_SCALE              = 1.f;
        static constexpr float MAX_CLOUD_SCALE              = 1.e7f;
        static constexpr float MIN_CLOUD_EDGE               = 0.001f;
    };

    struct SkySettings {
        Vector3 horizon{0.45f, 0.65f, 0.85f};
        Vector3 zenith{0.04f, 0.15f, 0.4f};
        Vector3 ground{0.08f, 0.08f, 0.1f};
    };
    struct HeightFogSettings {
        Vector3 color{0.5f, 0.6f, 0.7f};
        float   extinction               = 0.f;
        float   baseHeight               = 0.f;
        float   scaleHeight              = 1000.f;
        float   maxDistance              = 100000.f;
        float   directionalExponent      = 4.f;
        float   directionalStartDistance = 100.f;
    };
    struct CloudLayerSettings {
        Vector3 color{0.9f, 0.9f, 0.9f};
        float   coverage = 0.f;
        float   height   = 2000.f;
        float   scale    = 5000.f;
        float   edge     = 0.15f;
        Vector3 wind{10.f, 0.f, 0.f};
    };
    struct EnvironmentValues {
        SkySettings                 sky;
        HeightFogSettings           fog;
        CloudLayerSettings          clouds;
        PhysicalEnvironmentSettings physical;
    };
    struct EnvironmentWeatherBinding {
        bool cloudCoverage   = false;
        bool cloudWind       = false;
        bool fogExtinction   = false;
        bool simulationClock = false;
        bool requireWeather  = false;
    };
    struct EnvironmentSettings {
        EnvironmentValues         values;
        bool                      enabled    = true;
        bool                      skyEnabled = true;
        EnvironmentWeatherBinding weather;
        CelestialSettings         celestial;
    };
    struct CelestialLightSettings {
        bool moon = false;
    };
    bool                       UsesWeather(const EnvironmentSettings &);
    std::optional<std::string> ValidateEnvironmentValues(const EnvironmentValues &);
    std::optional<std::string> ValidateEnvironment(const EnvironmentSettings &);
} // namespace sky::weather
