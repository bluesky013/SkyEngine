//
// Created on 2026/12/13.
//

#include <framework/interface/IModule.h>
#include <weather/builder/WeatherPresetBuilder.h>

namespace sky::weather {
    class WeatherBuilderModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterWeatherBuilder();
        }
    };
} // namespace sky::weather
REGISTER_MODULE_TAGGED(sky::weather::WeatherBuilderModule)
