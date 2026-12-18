//
// Created on 2026/12/02.
//

#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>
#include <pcg/city/assets/CityAssets.h>

namespace sky::pcg::city {
    class CityMetadata final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterCityAssets(SerializationContext::Get());
        }
    };
} // namespace sky::pcg::city

REGISTER_MODULE_TAGGED(sky::pcg::city::CityMetadata)
