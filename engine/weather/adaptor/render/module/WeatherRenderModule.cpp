//
// Created on 2026/11/10.
//
#include <aurora/adaptor/renderer/SceneRenderExtensionSourceRegistry.h>
#include <framework/interface/IModule.h>
#include <framework/interface/Interface.h>
#include <weather/adaptor/CelestialLightComponent.h>
#include <weather/adaptor/EnvironmentComponent.h>
#include <weather/adaptor/EnvironmentFrameEvaluator.h>
#include <weather/adaptor/EnvironmentRenderSource.h>

namespace sky::weather {
    class WeatherRenderModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            EnvironmentComponent::Reflect(SerializationContext::Get());
            CelestialLightComponent::Reflect(SerializationContext::Get());
        }
        bool Init(const StartArguments &) override
        {
            if (source || Interface<aurora::ISceneLightInputProvider>::Get()->GetApi())
                return false;
            auto candidate = std::make_unique<EnvironmentRenderSource>(
                aurora::RenderFeatureId{aurora::BuiltinRenderFeatureIndex::WEATHER, ++generation}, evaluator);
            if (!aurora::SceneRenderExtensionSourceRegistry::Get()->Register(*candidate))
                return false;
            source = std::move(candidate);
            Interface<aurora::ISceneLightInputProvider>::Get()->Register(lights);
            return true;
        }
        void Shutdown() override
        {
            auto *service = Interface<aurora::ISceneLightInputProvider>::Get();
            if (service->GetApi() == &lights)
                service->UnRegister();
            if (!source)
                return;
            source->RequestRetire();
            aurora::SceneRenderExtensionSourceRegistry::Get()->UnRegister(*source);
            source.reset();
        }

    private:
        std::shared_ptr<EnvironmentFrameEvaluator> evaluator = std::make_shared<EnvironmentFrameEvaluator>();
        WeatherLightInputs                         lights{evaluator};
        std::unique_ptr<EnvironmentRenderSource>   source;
        uint32_t                                   generation = 0;
    };
} // namespace sky::weather
REGISTER_MODULE_TAGGED(sky::weather::WeatherRenderModule)
