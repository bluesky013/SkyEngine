//
// Created on 2026/11/10.
//

#pragma once

#include <weather/WeatherSnapshot.h>

namespace sky::weather {
    struct WeatherLimits {
        static constexpr double   MIN_STEP_SECONDS       = 0.001;
        static constexpr double   MAX_STEP_SECONDS       = 60.0;
        static constexpr double   MIN_DAY_SECONDS        = 1.0;
        static constexpr double   MAX_DAY_SECONDS        = 1.e9;
        static constexpr double   MAX_TIME_SCALE         = 10000.0;
        static constexpr uint32_t MAX_STEPS              = 1024;
        static constexpr uint32_t MAX_COMMAND_CAPACITY   = 4096;
        static constexpr double   MAX_SIMULATION_SECONDS = 1.e12;
        static constexpr double   MAX_TRANSITION_SECONDS = 1.e9;
        static constexpr double   MAX_ELAPSED_SECONDS    = 1.e6;
        static constexpr uint64_t MAX_TICK               = 1000000000000000ULL;
        static constexpr uint64_t MAX_COMMAND_ID         = 1000000000000000ULL;
    };

    struct WeatherConfig {
        WeatherState initial;
        double       stepSeconds     = 0.1;
        double       daySeconds      = 86400.0;
        double       timeScale       = 1.0;
        uint32_t     maxSteps        = 4;
        uint32_t     commandCapacity = 256;
        bool         paused          = false;
    };

    enum class WeatherCommandType : uint32_t { TRANSITION, PAUSE, RESUME, SEEK, SET_TIME_SCALE, END };
    struct WeatherCommand {
        WeatherCommandType type = WeatherCommandType::TRANSITION;
        WeatherState       target;
        // Transition duration, absolute seek seconds or time scale, according to type.
        double value = 0.0;
    };
    enum class WeatherCommandOutcome : uint32_t { APPLIED, CANCELLED, END };
    struct WeatherCommandCompletion {
        uint64_t              id      = 0;
        WeatherCommandOutcome outcome = WeatherCommandOutcome::APPLIED;
    };

    struct WeatherCheckpoint {
        WeatherConfig config;
        WeatherState  source;
        WeatherState  target;
        double        simulationSeconds  = 0.0;
        double        transitionStart    = 0.0;
        double        transitionDuration = 0.0;
        double        timeDebt           = 0.0;
        double        timeScale          = 1.0;
        uint64_t      tick               = 0;
        uint64_t      nextCommandId      = 1;
        bool          paused             = false;
    };

    struct WeatherDiagnostics {
        double   timeDebt          = 0.0;
        uint32_t pendingCommands   = 0;
        uint32_t unreadCompletions = 0;
        bool     ready             = false;
        bool     stopped           = false;
    };

    WeatherStatus ValidateWeatherConfig(const WeatherConfig &value);
    WeatherStatus ValidateWeatherCheckpoint(const WeatherCheckpoint &value);
    WeatherState  EvaluateWeather(const WeatherCheckpoint &value);
} // namespace sky::weather
