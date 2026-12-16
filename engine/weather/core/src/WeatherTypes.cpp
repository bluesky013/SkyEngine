//
// Created on 2026/11/10.
//

#include <weather/WeatherTypes.h>

#include <algorithm>
#include <cmath>
#include <unordered_set>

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
        bool FiniteMatrix(const Matrix4 &matrix)
        {
            for (uint32_t c = 0; c < 4; ++c) {
                for (uint32_t r = 0; r < 4; ++r) {
                    if (!std::isfinite(matrix[c][r]))
                        return false;
                }
            }
            return true;
        }
        float Smoothstep(double t)
        {
            const double clamped = std::clamp(t, 0.0, 1.0);
            return static_cast<float>(clamped * clamped * (3.0 - 2.0 * clamped));
        }
        float VolumeInfluence(const WeatherVolume &volume, const Vector3 &position)
        {
            if (volume.weight <= 0.f)
                return 0.f;
            const Vector4 local4 = volume.worldToLocal * Vector4(position.x, position.y, position.z, 1.f);
            if (!std::isfinite(local4.x) || !std::isfinite(local4.y) || !std::isfinite(local4.z))
                return 0.f;
            float distance = 0.f;
            if (volume.shape == WeatherVolumeShape::BOX) {
                const float dx = std::max(0.f, std::abs(local4.x) - volume.halfExtents.x);
                const float dy = std::max(0.f, std::abs(local4.y) - volume.halfExtents.y);
                const float dz = std::max(0.f, std::abs(local4.z) - volume.halfExtents.z);
                distance       = std::sqrt(dx * dx + dy * dy + dz * dz);
            } else if (volume.shape == WeatherVolumeShape::SPHERE) {
                const float len = std::sqrt(local4.x * local4.x + local4.y * local4.y + local4.z * local4.z);
                distance        = std::max(0.f, len - volume.radius);
            } else {
                return 0.f;
            }
            if (distance <= 0.f)
                return volume.weight;
            if (volume.blendDistance <= 0.f || distance >= volume.blendDistance)
                return 0.f;
            return Smoothstep(1.0 - static_cast<double>(distance) / static_cast<double>(volume.blendDistance)) * volume.weight;
        }
        WeatherState SamplePoint(const WeatherState &base, std::span<const WeatherVolume> volumes, const Vector3 &position)
        {
            WeatherState result = base;
            for (const auto &volume : volumes) {
                const float alpha = VolumeInfluence(volume, position);
                if (alpha > 0.f)
                    result = BlendWeatherState(result, volume.state, alpha);
            }
            return result;
        }
    } // namespace

    WeatherState BlendWeatherState(const WeatherState &a, const WeatherState &b, float weight)
    {
        if (weight <= 0.f)
            return a;
        if (weight >= 1.f)
            return b;
        const auto blend = [weight](float lhs, float rhs) { return std::lerp(lhs, rhs, weight); };
        return {blend(a.temperature, b.temperature),
                blend(a.humidity, b.humidity),
                {blend(a.wind.x, b.wind.x), blend(a.wind.y, b.wind.y), blend(a.wind.z, b.wind.z)},
                blend(a.rainRate, b.rainRate),
                blend(a.snowRate, b.snowRate),
                blend(a.cloudCoverage, b.cloudCoverage),
                blend(a.extinction, b.extinction)};
    }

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

    WeatherStatus ValidateWeatherVolume(const WeatherVolume &value)
    {
        if (!value.id)
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather volume requires a non-empty id"};
        if (static_cast<uint32_t>(value.shape) >= static_cast<uint32_t>(WeatherVolumeShape::END))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid Weather volume shape"};
        if (!FiniteMatrix(value.worldToLocal))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather volume transform must be finite"};
        if (value.shape == WeatherVolumeShape::BOX) {
            if (!InRange(value.halfExtents.x, 1.e-4, WeatherVolumeLimits::MAX_HALF_EXTENT) ||
                !InRange(value.halfExtents.y, 1.e-4, WeatherVolumeLimits::MAX_HALF_EXTENT) ||
                !InRange(value.halfExtents.z, 1.e-4, WeatherVolumeLimits::MAX_HALF_EXTENT)) {
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather box volume half-extents must be positive and within limits"};
            }
        } else if (!InRange(value.radius, 1.e-4, WeatherVolumeLimits::MAX_RADIUS)) {
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather sphere volume radius must be positive and within limits"};
        }
        if (!InRange(value.blendDistance, 0.0, WeatherVolumeLimits::MAX_BLEND_DISTANCE) || !InRange(value.weight, 0.0, 1.0))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather volume blend distance or weight is outside supported limits"};
        return ValidateWeatherState(value.state);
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

    WeatherStatus ValidateWeatherLayer(const WeatherLayerState &value)
    {
        if (value.id.empty() || value.id.size() > WeatherLimits::MAX_LAYER_ID_LENGTH || value.id.find('\0') != std::string::npos)
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather layer id must be non-empty and within length limits"};
        if (!InRange(value.sourceWeight, 0.0, 1.0) || !InRange(value.targetWeight, 0.0, 1.0) ||
            !InRange(value.fadeStart, 0.0, WeatherLimits::MAX_SIMULATION_SECONDS) ||
            !InRange(value.fadeDuration, 0.0, WeatherLimits::MAX_TRANSITION_SECONDS)) {
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather layer weight or fade timing is invalid"};
        }
        return ValidateWeatherState(value.state);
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
        if (value.layers.size() > WeatherLimits::MAX_LAYERS)
            return WeatherError{WeatherErrorCode::CAPACITY, "Weather checkpoint layer count exceeds limit"};
        std::unordered_set<std::string> seen;
        seen.reserve(value.layers.size());
        for (const auto &layer : value.layers) {
            if (const auto error = ValidateWeatherLayer(layer))
                return error;
            if (!seen.insert(layer.id).second)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather checkpoint contains duplicate layer ids"};
        }
        return {};
    }

    float EvaluateWeatherLayerWeight(const WeatherLayerState &layer, double simulationSeconds)
    {
        if (layer.fadeDuration <= 0.0)
            return layer.targetWeight;
        const double t = (simulationSeconds - layer.fadeStart) / layer.fadeDuration;
        if (t <= 0.0)
            return layer.sourceWeight;
        if (t >= 1.0)
            return layer.targetWeight;
        return std::lerp(layer.sourceWeight, layer.targetWeight, Smoothstep(t));
    }

    WeatherState EvaluateBaseWeather(const WeatherCheckpoint &value)
    {
        if (value.transitionDuration == 0.0)
            return value.target;
        const auto t = std::clamp((value.simulationSeconds - value.transitionStart) / value.transitionDuration, 0.0, 1.0);
        if (t <= 0.0)
            return value.source;
        if (t >= 1.0)
            return value.target;
        return BlendWeatherState(value.source, value.target, Smoothstep(t));
    }

    WeatherState EvaluateWeather(const WeatherCheckpoint &value)
    {
        WeatherState result = EvaluateBaseWeather(value);
        if (value.layers.empty())
            return result;
        std::vector<const WeatherLayerState *> ordered;
        ordered.reserve(value.layers.size());
        for (const auto &layer : value.layers)
            ordered.push_back(&layer);
        std::sort(ordered.begin(), ordered.end(), [](const WeatherLayerState *lhs, const WeatherLayerState *rhs) {
            return lhs->priority != rhs->priority ? lhs->priority < rhs->priority : lhs->id < rhs->id;
        });
        for (const auto *layer : ordered) {
            const float weight = EvaluateWeatherLayerWeight(*layer, value.simulationSeconds);
            if (weight > 0.f)
                result = BlendWeatherState(result, layer->state, weight);
        }
        return result;
    }

    WeatherStatus WeatherSnapshot::Sample(const Vector3 &position, WeatherState &out) const
    {
        if (!Finite(position))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather sample position must be finite"};
        out = volumes.empty() ? state : SamplePoint(state, volumes, position);
        return {};
    }

    WeatherStatus WeatherSnapshot::SampleBatch(std::span<const Vector3> positions, std::span<WeatherState> out) const
    {
        if (positions.size() != out.size() || !std::all_of(positions.begin(), positions.end(), Finite))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather sample batch requires matching sizes and finite positions"};
        if (volumes.empty()) {
            std::fill(out.begin(), out.end(), state);
            return {};
        }
        for (size_t i = 0; i < positions.size(); ++i)
            out[i] = SamplePoint(state, volumes, positions[i]);
        return {};
    }
} // namespace sky::weather
