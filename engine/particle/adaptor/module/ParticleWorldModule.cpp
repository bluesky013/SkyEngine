#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <particle/world/ParticleComponent.h>
#include <particle/world/ParticleSystem.h>

#include <memory>

namespace sky::particle {
    class ParticleWorldModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            ParticleComponent::Reflect(SerializationContext::Get());
        }
        bool Init(const StartArguments &) override
        {
            auto       &registry = WorldSubSystemRegistry::Get();
            const auto *schema   = registry.GetPersistentSchema(Name(ParticleSystem::NAME.data()), false);
            if (registered || registry.IsRegistered(Name(ParticleSystem::NAME.data())) || !schema ||
                schema->configType != TypeInfoObj<ParticleWorldConfig>::Get()->RtInfo() || !schema->makeDefaultConfig || !schema->validate ||
                !schema->collectAssetReferences)
                return false;
            auto registration     = *schema;
            registration.validate = [](const Any &config, std::string &error) {
                const auto *value = config.GetAsConst<ParticleWorldConfig>();
                if (config && !value) {
                    error = "Particle World config requires its exact persistent type";
                    return false;
                }
                return ValidateParticleWorldConfig(value ? *value : ParticleWorldConfig{}, error);
            };
            registration.factory = [](World &, const Any &config) -> std::unique_ptr<IWorldSubSystem> {
                const auto *value = config.GetAsConst<ParticleWorldConfig>();
                if (config && !value)
                    return {};
                auto system = std::make_unique<ParticleSystem>();
                if (!system->SetConfig(value ? *value : ParticleWorldConfig{}))
                    return {};
                return system;
            };
            registered = registry.Register(Name(ParticleSystem::NAME.data()), std::move(registration));
            return registered;
        }
        void Shutdown() override
        {
            if (registered) {
                WorldSubSystemRegistry::Get().Unregister(Name(ParticleSystem::NAME.data()));
                registered = false;
            }
        }

    private:
        bool registered = false;
    };
} // namespace sky::particle
REGISTER_MODULE_TAGGED(sky::particle::ParticleWorldModule)
