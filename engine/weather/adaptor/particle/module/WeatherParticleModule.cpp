//
// Created on 2026/11/11.
//
#include <framework/interface/IModule.h>
#include <framework/interface/Interface.h>
#include <weather/particle/PrecipitationComponent.h>
#include <weather/particle/WeatherParticleInputs.h>

namespace sky::weather {
    class WeatherParticleModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            PrecipitationComponent::Reflect(SerializationContext::Get());
        }
        bool Init(const StartArguments &) override
        {
            auto *service = Interface<particle::IParticleInputProvider>::Get();
            if (service->GetApi())
                return false;
            service->Register(provider);
            return true;
        }
        void Shutdown() override
        {
            auto *service = Interface<particle::IParticleInputProvider>::Get();
            if (service->GetApi() == &provider)
                service->UnRegister();
        }

    private:
        WeatherParticleInputs provider;
    };
} // namespace sky::weather
REGISTER_MODULE_TAGGED(sky::weather::WeatherParticleModule)
