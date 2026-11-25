//
// Created on 2026/11/10.
//

#pragma once

#include <core/math/Vector3.h>
#include <core/util/Uuid.h>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>

namespace sky::weather {
    struct WeatherStateLimits {
        static constexpr float MIN_TEMPERATURE        = 1.f;
        static constexpr float MAX_TEMPERATURE        = 1000.f;
        static constexpr float MAX_WIND_COMPONENT     = 10000.f;
        static constexpr float MAX_PRECIPITATION_RATE = 1000.f;
        static constexpr float MAX_EXTINCTION         = 1000.f;
    };

    enum class WeatherErrorCode : uint32_t { INVALID_ARGUMENT, NOT_READY, STOPPED, CAPACITY, BUSY, INCOMPATIBLE };
    struct WeatherError {
        WeatherErrorCode code;
        std::string      message;
    };
    using WeatherStatus = std::optional<WeatherError>;
    template <typename T>
    using WeatherResult = std::variant<WeatherError, T>;

    struct WeatherState {
        float   temperature = 288.15f;
        float   humidity    = 0.5f;
        Vector3 wind{};
        float   rainRate      = 0.f;
        float   snowRate      = 0.f;
        float   cloudCoverage = 0.f;
        float   extinction    = 0.f;
    };

    struct WeatherStamp {
        Uuid     world;
        uint64_t generation    = 0;
        uint64_t revision      = 0;
        uint64_t tick          = 0;
        uint64_t clockRevision = 0;
    };

    // Global W1 coverage; positions are finite local-world meters and wind is velocity in m/s.
    struct WeatherSnapshot {
        WeatherStamp stamp;
        WeatherState state;
        double       simulationSeconds = 0.0;
        double       secondsWithinDay  = 0.0;
        uint64_t     day               = 0;
        bool         paused            = false;
        bool         stopped           = false;
        double       daySeconds        = 86400.0;

        WeatherStatus Sample(const Vector3 &position, WeatherState &out) const;
        WeatherStatus SampleBatch(std::span<const Vector3> positions, std::span<WeatherState> out) const;
    };

    WeatherStatus ValidateWeatherState(const WeatherState &value);
} // namespace sky::weather
