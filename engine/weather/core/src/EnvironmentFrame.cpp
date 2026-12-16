//
// Created on 2026/11/10.
//
#include <weather/EnvironmentFrame.h>

#include <cmath>

namespace sky::weather {
    namespace {
        double WrappedTravel(double seconds, double rate)
        {
            return rate == 0.0 ? 0.0 : std::fmod(seconds, double(ENVIRONMENT_CLOUD_MOTION_PERIOD) / std::abs(rate)) * rate;
        }
        bool ValidStamp(const WeatherStamp &stamp)
        {
            return stamp.world && stamp.generation != 0 && stamp.revision != 0;
        }

        WeatherResult<EnvironmentFrame> EvaluateEnvironmentImpl(const EnvironmentSettings &settings,
                                                                const WeatherSnapshot     *snapshot,
                                                                double                     hostSeconds,
                                                                const Vector3             *samplePosition)
        {
            if (auto error = ValidateEnvironment(settings))
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, *error};
            if (!std::isfinite(hostSeconds))
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Environment host time must be finite"};
            EnvironmentFrame frame;
            frame.values           = settings.values;
            frame.enabled          = settings.enabled;
            frame.skyEnabled       = settings.skyEnabled;
            frame.animationSeconds = hostSeconds;
            if (UsesWeather(settings)) {
                if (!snapshot || snapshot->stopped) {
                    if (settings.weather.requireWeather)
                        return WeatherError{WeatherErrorCode::NOT_READY, "Environment requires a live Weather snapshot"};
                } else {
                    if (!ValidStamp(snapshot->stamp) || !std::isfinite(snapshot->simulationSeconds) || snapshot->simulationSeconds < 0.0)
                        return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid Weather snapshot identity or clock"};
                    WeatherState sampled = snapshot->state;
                    if (samplePosition) {
                        if (auto error = snapshot->Sample(*samplePosition, sampled))
                            return *error;
                    }
                    if (auto error = ValidateWeatherState(sampled))
                        return *error;
                    frame.source        = snapshot->stamp;
                    const auto &binding = settings.weather;
                    if (binding.cloudCoverage)
                        frame.values.clouds.coverage = sampled.cloudCoverage;
                    if (binding.cloudWind)
                        frame.values.clouds.wind = sampled.wind;
                    if (binding.fogExtinction)
                        frame.values.fog.extinction = sampled.extinction;
                    if (binding.simulationClock) {
                        frame.weatherClock     = true;
                        frame.animationSeconds = snapshot->simulationSeconds;
                    }
                }
            }
            auto celestial = EvaluateCelestial(settings.celestial, snapshot);
            if (auto *error = std::get_if<WeatherError>(&celestial))
                return *error;
            frame.celestial    = std::get<CelestialFrame>(celestial);
            const auto &clouds = frame.values.clouds;
            frame.cloudOffset  = {static_cast<float>(WrappedTravel(frame.animationSeconds, double(clouds.wind.x) / clouds.scale)),
                                  static_cast<float>(WrappedTravel(frame.animationSeconds, double(clouds.wind.z) / clouds.scale))};
            // Float rounding at the periodic boundary maps to the equivalent zero phase.
            frame.cloudOffset.x = std::fmod(frame.cloudOffset.x, float(ENVIRONMENT_CLOUD_MOTION_PERIOD));
            frame.cloudOffset.y = std::fmod(frame.cloudOffset.y, float(ENVIRONMENT_CLOUD_MOTION_PERIOD));
            if (auto error = ValidateEnvironmentFrame(frame))
                return *error;
            return frame;
        }
    } // namespace

    WeatherStatus ValidateEnvironmentFrame(const EnvironmentFrame &frame)
    {
        if (auto error = ValidateEnvironmentValues(frame.values))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, *error};
        if (auto error = ValidateCelestialFrame(frame.celestial))
            return error;
        if (!std::isfinite(frame.animationSeconds) || !std::isfinite(frame.cloudOffset.x) || !std::isfinite(frame.cloudOffset.y) ||
            std::abs(frame.cloudOffset.x) >= float(ENVIRONMENT_CLOUD_MOTION_PERIOD) ||
            std::abs(frame.cloudOffset.y) >= float(ENVIRONMENT_CLOUD_MOTION_PERIOD) || (frame.source && !ValidStamp(*frame.source)) ||
            (frame.weatherClock && (!frame.source || frame.animationSeconds < 0.0)))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid environment animation or source stamp"};
        return {};
    }

    WeatherResult<EnvironmentFrame> EvaluateEnvironment(const EnvironmentSettings &settings, const WeatherSnapshot *snapshot, double hostSeconds)
    {
        return EvaluateEnvironmentImpl(settings, snapshot, hostSeconds, nullptr);
    }

    WeatherResult<EnvironmentFrame> EvaluateEnvironmentAt(const EnvironmentSettings &settings,
                                                          const WeatherSnapshot     *snapshot,
                                                          double                     hostSeconds,
                                                          const Vector3             &samplePosition)
    {
        return EvaluateEnvironmentImpl(settings, snapshot, hostSeconds, &samplePosition);
    }

    WeatherStatus ContinueEnvironmentMotion(EnvironmentFrame &next, const EnvironmentFrame &previous)
    {
        if (auto error = ValidateEnvironmentFrame(next))
            return error;
        if (auto error = ValidateEnvironmentFrame(previous))
            return error;
        if (next.source.has_value() != previous.source.has_value())
            return {};
        if (next.source) {
            if (next.source->world != previous.source->world || next.source->generation != previous.source->generation)
                return {};
            if (next.source->revision < previous.source->revision)
                return WeatherError{WeatherErrorCode::INCOMPATIBLE, "Environment received an older Weather revision"};
            if (next.source->clockRevision != previous.source->clockRevision)
                return {};
        }
        if (next.weatherClock != previous.weatherClock || next.animationSeconds < previous.animationSeconds ||
            next.values.clouds.scale != previous.values.clouds.scale)
            return {};
        const double delta = next.animationSeconds - previous.animationSeconds;
        if (!std::isfinite(delta))
            return {};
        const auto phase = [&](float oldPhase, float a, float b) {
            const double rate = (double(a) + b) * 0.5 / next.values.clouds.scale;
            return std::fmod(static_cast<float>(std::fmod(double(oldPhase) + WrappedTravel(delta, rate), double(ENVIRONMENT_CLOUD_MOTION_PERIOD))),
                             float(ENVIRONMENT_CLOUD_MOTION_PERIOD));
        };
        next.cloudOffset = {phase(previous.cloudOffset.x, previous.values.clouds.wind.x, next.values.clouds.wind.x),
                            phase(previous.cloudOffset.y, previous.values.clouds.wind.z, next.values.clouds.wind.z)};
        return {};
    }
} // namespace sky::weather
