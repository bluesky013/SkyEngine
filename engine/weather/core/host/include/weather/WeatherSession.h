//
// Created on 2026/11/10.
//

#pragma once

#include <weather/IWeatherSession.h>

#include <mutex>

namespace sky::weather {
    class WeatherSession final : public IWeatherSession {
    public:
        WeatherStatus Init(const WeatherConfig &, const Uuid &world, uint64_t generation);
        // A suspended host still publishes controls, but preserves simulation time and accumulated debt.
        // Valid controls complete even if the time increment fails; failed increments preserve existing debt.
        WeatherStatus Advance(double elapsedSeconds, bool advanceTime = true);
        void          Stop();
        WeatherStatus Save(WeatherCheckpoint &out) const override;
        WeatherStatus Restore(const WeatherCheckpoint &value) override;

        WeatherResult<uint64_t>                Enqueue(const WeatherCommand &) override;
        std::shared_ptr<const WeatherSnapshot> AcquireSnapshot() const override;
        std::vector<WeatherCommandCompletion>  DrainCompletions() override;
        WeatherDiagnostics                     GetDiagnostics() const override;

    private:
        void                                             Publish();
        WeatherCheckpoint                                state;
        WeatherStamp                                     stamp;
        std::vector<std::pair<uint64_t, WeatherCommand>> pending;
        std::vector<WeatherCommandCompletion>            completions;
        mutable std::mutex                               publishedMutex;
        std::shared_ptr<const WeatherSnapshot>           published;
        bool                                             ready   = false;
        bool                                             stopped = false;
    };
} // namespace sky::weather
