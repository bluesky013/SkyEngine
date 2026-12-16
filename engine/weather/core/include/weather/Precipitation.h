//
// Created on 2026/11/11.
//
#pragma once

#include <weather/WeatherSnapshot.h>

namespace sky::weather {
    struct PrecipitationLimits {
        static constexpr float MIN_REFERENCE_RATE = 0.000001f;
        static constexpr float MAX_WIND_INFLUENCE = 10.f;
        static constexpr float MAX_RATE_SCALE     = 10000.f;
    };

    struct PrecipitationSettings {
        bool snow = false;
        // Same water-equivalent kg/m2/s units as WeatherState.
        float referenceRate = 0.003f;
        float exposure      = 1.f;
        float windInfluence = 1.f;
        bool  followPause   = true;
    };
    struct PrecipitationFrame {
        float        rateScale = 0.f;
        float        exposure  = 1.f;
        Vector3      advectionVelocity{};
        bool         paused = false;
        WeatherStamp source;
    };
    WeatherStatus                     ValidatePrecipitation(const PrecipitationSettings &);
    WeatherResult<PrecipitationFrame> EvaluatePrecipitation(const PrecipitationSettings &, const WeatherSnapshot &);
    WeatherResult<PrecipitationFrame> EvaluatePrecipitationAt(const PrecipitationSettings &, const WeatherSnapshot &, const Vector3 &samplePosition);
} // namespace sky::weather
