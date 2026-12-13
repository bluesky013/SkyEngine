//
// Created on 2026/11/11.
//
#include <weather/Precipitation.h>

#include <cmath>

namespace sky::weather {
    WeatherStatus ValidatePrecipitation(const PrecipitationSettings &settings)
    {
        if (!std::isfinite(settings.referenceRate) || settings.referenceRate < PrecipitationLimits::MIN_REFERENCE_RATE ||
            settings.referenceRate > WeatherStateLimits::MAX_PRECIPITATION_RATE || !std::isfinite(settings.exposure) || settings.exposure < 0.f ||
            settings.exposure > 1.f || !std::isfinite(settings.windInfluence) || settings.windInfluence < 0.f ||
            settings.windInfluence > PrecipitationLimits::MAX_WIND_INFLUENCE)
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid precipitation reference rate, exposure or wind influence"};
        return {};
    }
    WeatherResult<PrecipitationFrame> EvaluatePrecipitation(const PrecipitationSettings &settings, const WeatherSnapshot &snapshot)
    {
        if (auto error = ValidatePrecipitation(settings))
            return *error;
        if (snapshot.stopped)
            return WeatherError{WeatherErrorCode::STOPPED, "Precipitation requires a live Weather snapshot"};
        if (!snapshot.stamp.world || !snapshot.stamp.generation || !snapshot.stamp.revision)
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid precipitation source stamp"};
        if (auto error = ValidateWeatherState(snapshot.state))
            return *error;
        PrecipitationFrame frame;
        frame.rateScale = (settings.snow ? snapshot.state.snowRate : snapshot.state.rainRate) / settings.referenceRate;
        if (frame.rateScale > PrecipitationLimits::MAX_RATE_SCALE)
            return WeatherError{WeatherErrorCode::CAPACITY, "Precipitation rate multiplier exceeds 10000"};
        frame.exposure          = settings.exposure;
        frame.advectionVelocity = snapshot.state.wind * settings.windInfluence;
        frame.paused            = settings.followPause && snapshot.paused;
        frame.source            = snapshot.stamp;
        return frame;
    }
} // namespace sky::weather
