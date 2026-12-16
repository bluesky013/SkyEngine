//
// Created on 2026/11/10.
//

#include <core/logger/Logger.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>
#include <weather/world/WeatherSystem.h>
#include <weather/world/WeatherVolumeComponent.h>

namespace sky::weather {
    class WeatherWorldModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            WeatherVolumeComponent::Reflect(SerializationContext::Get());
        }
        bool Init(const StartArguments &) override
        {
            std::string error;
            registered = RegisterWeatherWorld(error);
            if (!registered)
                LOG_E("Weather.World", "%s", error.c_str());
            return registered;
        }
        void Shutdown() override
        {
            if (registered)
                UnregisterWeatherWorld();
            registered = false;
        }

    private:
        bool registered = false;
    };
} // namespace sky::weather
REGISTER_MODULE_TAGGED(sky::weather::WeatherWorldModule)
