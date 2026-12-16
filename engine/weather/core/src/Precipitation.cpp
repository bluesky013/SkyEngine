//
// Created on 2026/11/11.
//
#include <weather/Precipitation.h>

#include <cmath>

namespace sky::weather {
    namespace {
        WeatherResult<PrecipitationFrame> EvaluatePrecipitationImpl(const PrecipitationSettings &settings,
                                                                    const WeatherSnapshot       &snapshot,
                                                                    const Vector3               *samplePosition)
        {
            if (auto error = ValidatePrecipitation(settings))
                return *error;
            if (snapshot.stopped)
                return WeatherError{WeatherErrorCode::STOPPED, "Precipitation requires a live Weather snapshot"};
            if (!snapshot.stamp.world || !snapshot.stamp.generation || !snapshot.stamp.revision)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid precipitation source stamp"};
            WeatherState sampled = snapshot.state;
            if (samplePosition) {
                if (auto error = snapshot.Sample(*samplePosition, sampled))
                    return *error;
            }
            if (auto error = ValidateWeatherState(sampled))
                return *error;
            PrecipitationFrame frame;
            frame.rateScale = (settings.snow ? sampled.snowRate : sampled.rainRate) / settings.referenceRate;
            if (frame.rateScale > PrecipitationLimits::MAX_RATE_SCALE)
                return WeatherError{WeatherErrorCode::CAPACITY, "Precipitation rate multiplier exceeds 10000"};
            frame.exposure          = settings.exposure;
            frame.advectionVelocity = sampled.wind * settings.windInfluence;
            frame.paused            = settings.followPause && snapshot.paused;
            frame.source            = snapshot.stamp;
            return frame;
        }
    } // namespace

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
        return EvaluatePrecipitationImpl(settings, snapshot, nullptr);
    }

    WeatherResult<PrecipitationFrame> EvaluatePrecipitationAt(const PrecipitationSettings &settings,
                                                              const WeatherSnapshot       &snapshot,
                                                              const Vector3               &samplePosition)
    {
        return EvaluatePrecipitationImpl(settings, snapshot, &samplePosition);
    }
} // namespace sky::weather
