#include <particle/world/ParticleComponent.h>

#include <framework/serialization/PropertyCommon.h>
#include <framework/world/ComponentFactory.h>
#include <particle/world/ParticleSystem.h>

namespace sky::particle {
    void ParticleComponent::Reflect(SerializationContext *context)
    {
        const ParticleComponentData defaults;
        context->Register<ParticleComponentData>("ParticleComponentData")
            .Member<&ParticleComponentData::effect>("effect")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(std::string("ParticleEffect")))
            .Member<&ParticleComponentData::autoplay>("autoplay")
            .Member<&ParticleComponentData::loop>("loop")
            .Member<&ParticleComponentData::visible>("visible")
            .Member<&ParticleComponentData::rateScale>("rateScale")
            .Member<&ParticleComponentData::budget>("budget")
            .Member<&ParticleComponentData::externalInputs>("externalInputs")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(defaults.externalInputs))
            .Member<&ParticleComponentData::cameraRelative>("cameraRelative")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(defaults.cameraRelative))
            .Member<&ParticleComponentData::cameraOffset>("cameraOffset")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(defaults.cameraOffset))
            .Member<&ParticleComponentData::spawnHalfExtent>("spawnHalfExtent")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(defaults.spawnHalfExtent))
            .Member<&ParticleComponentData::soloEmitter>("soloEmitter")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(defaults.soloEmitter))
            .Member<&ParticleComponentData::userParamOverrides>("userParamOverrides")
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(defaults.userParamOverrides))
            .VerifyAllMembersRegistered();
        context->Register<ParticleComponent>(kParticleComponentName);
        ComponentFactory::Get()->RegisterComponent<ParticleComponent>("Particle", {Name(ParticleSystem::NAME.data())});
    }
} // namespace sky::particle
