#include <core/logger/Logger.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/world/ParticleWorldConfig.h>

namespace sky::particle {
    class ParticleAssetsModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            if (!RegisterParticleAssets(SerializationContext::Get()))
                LOG_E("Particle.Assets", "Particle reflection & asset metadata registration failed");
            if (!RegisterParticleWorldConfig(SerializationContext::Get()))
                LOG_E("Particle.Assets", "Particle World config metadata registration failed");
        }
        bool Init(const StartArguments &) override
        {
            const auto *node   = GetTypeNode(TypeInfo<ParticleWorldConfig>::RegisteredId());
            const auto *schema = WorldSubSystemRegistry::Get().GetPersistentSchema(Name("Particle"), false);
            return node && node->registrationStatus && schema && schema->configType == node->info && schema->makeDefaultConfig && schema->validate &&
                   schema->collectAssetReferences;
        }
    };
} // namespace sky::particle
REGISTER_MODULE_TAGGED(sky::particle::ParticleAssetsModule)
