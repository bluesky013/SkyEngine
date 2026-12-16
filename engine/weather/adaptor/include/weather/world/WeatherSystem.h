//
// Created on 2026/11/10.
//

#pragma once

#include <framework/world/World.h>
#include <weather/WeatherTypes.h>

#include <memory>

namespace sky::weather {
    class WeatherSession;

    class WeatherSystem final : public IWorldSubSystem {
    public:
        static constexpr std::string_view NAME = "Weather";
        WeatherStatus                     SetConfig(const WeatherConfig &value);
        void                              OnAttachToWorld(World &world) override;
        void                              OnDetachFromWorld(World &world) override;
        void                              OnWorldReset(World &world) override;
        void                              StartSimulation() override;
        void                              StopSimulation() override;
        void                              PreTick(float time) override;
        const WeatherStatus              &GetLastError() const;

    private:
        void                            ResetSession();
        World                          *world = nullptr;
        Uuid                            identity;
        uint64_t                        generation = 0;
        WeatherConfig                   config;
        std::shared_ptr<WeatherSession> session;
        std::vector<WeatherVolume>      lastVolumes;
        bool                            hasVolumeError = false;
        WeatherStatus                   lastError;
        bool                            running = false;
    };

    bool RegisterWeatherWorld(std::string &error);
    void UnregisterWeatherWorld();
} // namespace sky::weather
