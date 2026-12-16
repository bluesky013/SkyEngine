//
// Created on 2026/11/10.
//
#pragma once

#include <core/math/Vector2.h>
#include <cstdint>
#include <weather/EnvironmentSettings.h>
#include <weather/WeatherSnapshot.h>

namespace sky::weather {
    inline constexpr uint32_t ENVIRONMENT_CLOUD_MOTION_PERIOD = 4096;
    struct EnvironmentFrame {
        EnvironmentValues           values;
        Vector2                     cloudOffset{};
        double                      animationSeconds = 0.0;
        std::optional<WeatherStamp> source;
        bool                        enabled      = true;
        bool                        skyEnabled   = true;
        bool                        weatherClock = false;
        CelestialFrame              celestial;
    };

    WeatherStatus                   ValidateEnvironmentFrame(const EnvironmentFrame &);
    WeatherResult<EnvironmentFrame> EvaluateEnvironment(const EnvironmentSettings &, const WeatherSnapshot *, double hostSeconds);
    WeatherResult<EnvironmentFrame> EvaluateEnvironmentAt(const EnvironmentSettings &,
                                                          const WeatherSnapshot *,
                                                          double         hostSeconds,
                                                          const Vector3 &samplePosition);
    // Cosmetic integration at extraction cadence; discontinuities keep the freshly evaluated anchor.
    WeatherStatus ContinueEnvironmentMotion(EnvironmentFrame &next, const EnvironmentFrame &previous);
} // namespace sky::weather
