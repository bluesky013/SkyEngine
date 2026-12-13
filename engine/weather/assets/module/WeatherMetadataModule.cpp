//
// Created on 2026/11/10.
//

#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>
#include <weather/assets/WeatherArchive.h>

namespace sky::weather {
    class WeatherMetadataModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterWeatherMetadata(SerializationContext::Get());
        }
    };
} // namespace sky::weather
REGISTER_MODULE_TAGGED(sky::weather::WeatherMetadataModule)
