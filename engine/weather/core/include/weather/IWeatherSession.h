//
// Created on 2026/11/10.
//

#pragma once

#include <memory>
#include <vector>
#include <weather/WeatherTypes.h>

namespace sky::weather {
    // Acquisition and retained snapshot reads are thread-safe; all other operations use the host thread.
    class IWeatherSession {
    public:
        virtual ~IWeatherSession()                                                             = default;
        virtual WeatherResult<uint64_t>                Enqueue(const WeatherCommand &)         = 0;
        virtual std::shared_ptr<const WeatherSnapshot> AcquireSnapshot() const                 = 0;
        virtual std::vector<WeatherCommandCompletion>  DrainCompletions()                      = 0;
        virtual WeatherDiagnostics                     GetDiagnostics() const                  = 0;
        virtual WeatherStatus                          Save(WeatherCheckpoint &out) const      = 0;
        virtual WeatherStatus                          Restore(const WeatherCheckpoint &value) = 0;
        virtual WeatherStatus                          SetVolumes(std::vector<WeatherVolume>)
        {
            return WeatherError{WeatherErrorCode::INCOMPATIBLE, "Weather session does not support spatial volumes"};
        }
        // Applies admitted control commands and publishes immediately without advancing simulation time.
        virtual WeatherStatus ApplyPendingControls()
        {
            return {};
        }
        // Removes a single completion entry owned by the caller without consuming other callers' completions.
        virtual bool ConsumeCompletion(uint64_t commandId, WeatherCommandOutcome *outOutcome = nullptr)
        {
            (void)commandId;
            (void)outOutcome;
            return false;
        }
    };

    class IWeatherWorldProvider {
    public:
        virtual ~IWeatherWorldProvider()                                                   = default;
        virtual WeatherResult<std::shared_ptr<IWeatherSession>> Resolve(const Uuid &world) = 0;
    };
} // namespace sky::weather
