//
// Created on 2026/11/11.
//
#pragma once
#include <weather/WeatherSnapshot.h>
namespace sky::weather {
    struct CelestialLimits {
        static constexpr float HOURS_PER_DAY       = 24.f;
        static constexpr float MAX_LATITUDE        = 90.f;
        static constexpr float MAX_DECLINATION     = 90.f;
        static constexpr float MAX_COLOR           = 1000.f;
        static constexpr float MAX_LEGACY_RADIANCE = 1000.f;
        static constexpr float MAX_ILLUMINANCE     = 1.e6f;
        static constexpr float MAX_RGB_ILLUMINANCE = 1.4e7f;
        static constexpr float MIN_ANGULAR_RADIUS  = 0.0001f;
        static constexpr float MAX_ANGULAR_RADIUS  = 0.1f;
    };

    enum class CelestialLightUnit : uint32_t { LEGACY_RELATIVE, LUX, END };
    struct CelestialSettings {
        bool               enabled      = false;
        bool               weatherClock = false;
        float              hour         = 12.f;
        float              latitude     = 35.f;
        float              declination  = 0.f;
        Vector3            sunColor{1.f, 0.96f, 0.9f};
        Vector3            moonColor{0.6f, 0.7f, 1.f};
        float              sunIntensity  = 10.f;
        float              moonIntensity = 0.02f;
        float              sunRadius     = 0.00465f;
        float              moonRadius    = 0.0045f;
        CelestialLightUnit unit          = CelestialLightUnit::LEGACY_RELATIVE;
    };
    struct CelestialFrame {
        Vector3 sunDirection{0.f, 1.f, 0.f};
        Vector3 moonDirection{0.f, -1.f, 0.f};
        Vector3 sunRadiance{};
        Vector3 moonRadiance{};
        float   sunRadius  = 0.00465f;
        float   moonRadius = 0.0045f;
        // RGB beam illuminance before atmospheric attenuation; LUX uses unit-luminance chromaticity.
        CelestialLightUnit unit = CelestialLightUnit::LEGACY_RELATIVE;
    };
    WeatherStatus                 ValidateCelestial(const CelestialSettings &);
    WeatherStatus                 ValidateCelestialFrame(const CelestialFrame &);
    WeatherResult<CelestialFrame> EvaluateCelestial(const CelestialSettings &, const WeatherSnapshot *);
} // namespace sky::weather
