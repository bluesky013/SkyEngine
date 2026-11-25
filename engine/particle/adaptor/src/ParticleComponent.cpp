#include <particle/world/ParticleComponent.h>

#include <framework/serialization/PropertyCommon.h>
#include <framework/world/ComponentFactory.h>
#include <particle/world/ParticleSystem.h>

namespace sky::particle {
    void ParticleWorldConfig::Reflect(SerializationContext *context)
    {
        context->Register<ParticleWorldConfig>("ParticleWorldConfig")
            .Member<&ParticleWorldConfig::maxParticles>("maxParticles")
            .Member<&ParticleWorldConfig::simulate>("simulate")
            .Member<&ParticleWorldConfig::lodStart>("lodStart")
            .Member<&ParticleWorldConfig::lodEnd>("lodEnd")
            .Member<&ParticleWorldConfig::lodMinRate>("lodMinRate")
            .Member<&ParticleWorldConfig::cullDistance>("cullDistance");
    }

    void ParticleComponent::Reflect(SerializationContext *context)
    {
        const ParticleComponentData defaults;
        context->Register<ParticleComponentData>("ParticleComponentData")
            .Member<&ParticleComponentData::effect>("effect")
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
            .Property(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT), Any(defaults.spawnHalfExtent));
        context->Register<ParticleComponent>("ParticleComponent")
            .Member<&ParticleComponent::SetEffect, &ParticleComponent::GetEffect>("effect")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(std::string("ParticleEffect")))
            .Member<&ParticleComponent::SetAutoplay, &ParticleComponent::GetAutoplay>("autoplay")
            .Member<&ParticleComponent::SetLoop, &ParticleComponent::GetLoop>("loop")
            .Member<&ParticleComponent::SetVisible, &ParticleComponent::GetVisible>("visible")
            .Member<&ParticleComponent::SetRateScale, &ParticleComponent::GetRateScale>("rateScale")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.f))
            .Member<&ParticleComponent::SetBudget, &ParticleComponent::GetBudget>("budget")
            .Member<&ParticleComponent::SetExternalInputs, &ParticleComponent::GetExternalInputs>("externalInputs")
            .Member<&ParticleComponent::SetCameraRelative, &ParticleComponent::GetCameraRelative>("cameraRelative")
            .Member<&ParticleComponent::SetCameraOffset, &ParticleComponent::GetCameraOffset>("cameraOffset")
            .Member<&ParticleComponent::SetSpawnHalfExtent, &ParticleComponent::GetSpawnHalfExtent>("spawnHalfExtent");
        ComponentFactory::Get()->RegisterComponent<ParticleComponent>("Particle", {Name(ParticleSystem::NAME.data())});
    }
} // namespace sky::particle
