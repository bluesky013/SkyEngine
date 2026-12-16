//
// Created on 2026/11/10.
//

#pragma once

#include <weather/WeatherSnapshot.h>

#include <string>
#include <vector>

namespace sky::weather {
    struct WeatherLimits {
        static constexpr double   MIN_STEP_SECONDS       = 0.001;
        static constexpr double   MAX_STEP_SECONDS       = 60.0;
        static constexpr double   MIN_DAY_SECONDS        = 1.0;
        static constexpr double   MAX_DAY_SECONDS        = 1.e9;
        static constexpr double   MAX_TIME_SCALE         = 10000.0;
        static constexpr uint32_t MAX_STEPS              = 1024;
        static constexpr uint32_t MAX_COMMAND_CAPACITY   = 4096;
        static constexpr uint32_t MAX_LAYERS             = 32;
        static constexpr size_t   MAX_LAYER_ID_LENGTH    = 128;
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

    // Existing enum integer values are preserved; new commands are appended before END.
    enum class WeatherCommandType : uint32_t { TRANSITION, PAUSE, RESUME, SEEK, SET_TIME_SCALE, SET_LAYER, CLEAR_LAYER, END };
    struct WeatherCommand {
        WeatherCommandType type = WeatherCommandType::TRANSITION;
        WeatherState       target;
        // Transition/fade duration, absolute seek seconds or time scale, according to type.
        double      value = 0.0;
        std::string layerId;
        int32_t     priority = 0;
        float       weight   = 1.f;
    };
    enum class WeatherCommandOutcome : uint32_t { APPLIED, CANCELLED, END };
    struct WeatherCommandCompletion {
        uint64_t              id      = 0;
        WeatherCommandOutcome outcome = WeatherCommandOutcome::APPLIED;
    };

    struct WeatherLayerState {
        std::string  id;
        int32_t      priority     = 0;
        float        sourceWeight = 0.f;
        float        targetWeight = 0.f;
        double       fadeStart    = 0.0;
        double       fadeDuration = 0.0;
        WeatherState state;
    };

    struct WeatherCheckpoint {
        WeatherConfig                  config;
        WeatherState                   source;
        WeatherState                   target;
        double                         simulationSeconds  = 0.0;
        double                         transitionStart    = 0.0;
        double                         transitionDuration = 0.0;
        double                         timeDebt           = 0.0;
        double                         timeScale          = 1.0;
        uint64_t                       tick               = 0;
        uint64_t                       nextCommandId      = 1;
        bool                           paused             = false;
        std::vector<WeatherLayerState> layers;
    };

    struct WeatherDiagnostics {
        double   timeDebt          = 0.0;
        uint32_t pendingCommands   = 0;
        uint32_t unreadCompletions = 0;
        bool     ready             = false;
        bool     stopped           = false;
        uint32_t activeLayers      = 0;
        uint32_t activeVolumes     = 0;
    };

    WeatherStatus ValidateWeatherConfig(const WeatherConfig &value);
    WeatherStatus ValidateWeatherLayer(const WeatherLayerState &value);
    WeatherStatus ValidateWeatherCheckpoint(const WeatherCheckpoint &value);
    float         EvaluateWeatherLayerWeight(const WeatherLayerState &layer, double simulationSeconds);
    WeatherState  EvaluateBaseWeather(const WeatherCheckpoint &value);
    WeatherState  EvaluateWeather(const WeatherCheckpoint &value);
} // namespace sky::weather
