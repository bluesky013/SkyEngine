//
// Created on 2026/11/10.
//

#include <weather/WeatherTypes.h>

#include <algorithm>
#include <cmath>

namespace sky::weather {
    namespace {
        bool InRange(double value, double min, double max)
        {
            return std::isfinite(value) && value >= min && value <= max;
        }
        bool Finite(const Vector3 &value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }
    } // namespace

    WeatherStatus ValidateWeatherState(const WeatherState &value)
    {
        if (!InRange(value.temperature, WeatherStateLimits::MIN_TEMPERATURE, WeatherStateLimits::MAX_TEMPERATURE) ||
            !InRange(value.humidity, 0.0, 1.0) ||
            !InRange(value.wind.x, -WeatherStateLimits::MAX_WIND_COMPONENT, WeatherStateLimits::MAX_WIND_COMPONENT) ||
            !InRange(value.wind.y, -WeatherStateLimits::MAX_WIND_COMPONENT, WeatherStateLimits::MAX_WIND_COMPONENT) ||
            !InRange(value.wind.z, -WeatherStateLimits::MAX_WIND_COMPONENT, WeatherStateLimits::MAX_WIND_COMPONENT) ||
            !InRange(value.rainRate, 0.0, WeatherStateLimits::MAX_PRECIPITATION_RATE) ||
            !InRange(value.snowRate, 0.0, WeatherStateLimits::MAX_PRECIPITATION_RATE) || !InRange(value.cloudCoverage, 0.0, 1.0) ||
            !InRange(value.extinction, 0.0, WeatherStateLimits::MAX_EXTINCTION)) {
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather channels require finite supported physical values"};
        }
        return {};
    }

    WeatherStatus ValidateWeatherConfig(const WeatherConfig &value)
    {
        if (const auto error = ValidateWeatherState(value.initial))
            return error;
        if (!InRange(value.stepSeconds, WeatherLimits::MIN_STEP_SECONDS, WeatherLimits::MAX_STEP_SECONDS) ||
            !InRange(value.daySeconds, WeatherLimits::MIN_DAY_SECONDS, WeatherLimits::MAX_DAY_SECONDS) ||
            !InRange(value.timeScale, 0.0, WeatherLimits::MAX_TIME_SCALE) || value.maxSteps == 0 || value.maxSteps > WeatherLimits::MAX_STEPS ||
            value.commandCapacity == 0 || value.commandCapacity > WeatherLimits::MAX_COMMAND_CAPACITY) {
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather step, day, scale or capacity is outside its supported range"};
        }
        return {};
    }

    WeatherStatus ValidateWeatherCheckpoint(const WeatherCheckpoint &value)
    {
        if (const auto error = ValidateWeatherConfig(value.config))
            return error;
        if (const auto error = ValidateWeatherState(value.source))
            return error;
        if (const auto error = ValidateWeatherState(value.target))
            return error;
        if (!InRange(value.simulationSeconds, 0.0, WeatherLimits::MAX_SIMULATION_SECONDS) ||
            !InRange(value.transitionStart, 0.0, WeatherLimits::MAX_SIMULATION_SECONDS) ||
            !InRange(value.transitionDuration, 0.0, WeatherLimits::MAX_TRANSITION_SECONDS) ||
            !InRange(value.timeDebt, 0.0, WeatherLimits::MAX_SIMULATION_SECONDS - value.simulationSeconds) ||
            !InRange(value.timeScale, 0.0, WeatherLimits::MAX_TIME_SCALE) || value.tick > WeatherLimits::MAX_TICK || value.nextCommandId == 0 ||
            value.nextCommandId > WeatherLimits::MAX_COMMAND_ID) {
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather checkpoint has invalid time or counters"};
        }
        return {};
    }

    WeatherState EvaluateWeather(const WeatherCheckpoint &value)
    {
        if (value.transitionDuration == 0.0)
            return value.target;
        const auto t = std::clamp((value.simulationSeconds - value.transitionStart) / value.transitionDuration, 0.0, 1.0);
        if (t <= 0.0)
            return value.source;
        if (t >= 1.0)
            return value.target;
        const auto  weight = static_cast<float>(t * t * (3.0 - 2.0 * t));
        const auto  blend  = [weight](float a, float b) { return std::lerp(a, b, weight); };
        const auto &a      = value.source;
        const auto &b      = value.target;
        return {blend(a.temperature, b.temperature),
                blend(a.humidity, b.humidity),
                {blend(a.wind.x, b.wind.x), blend(a.wind.y, b.wind.y), blend(a.wind.z, b.wind.z)},
                blend(a.rainRate, b.rainRate),
                blend(a.snowRate, b.snowRate),
                blend(a.cloudCoverage, b.cloudCoverage),
                blend(a.extinction, b.extinction)};
    }

    WeatherStatus WeatherSnapshot::Sample(const Vector3 &position, WeatherState &out) const
    {
        if (!Finite(position))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather sample position must be finite"};
        out = state;
        return {};
    }

    WeatherStatus WeatherSnapshot::SampleBatch(std::span<const Vector3> positions, std::span<WeatherState> out) const
    {
        if (positions.size() != out.size() || !std::all_of(positions.begin(), positions.end(), Finite))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather sample batch requires matching sizes and finite positions"};
        std::fill(out.begin(), out.end(), state);
        return {};
    }
} // namespace sky::weather
