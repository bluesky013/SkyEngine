#include <content/assets/ContentReflection.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/TransformComponent.h>
#include <gtest/gtest.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/world/ParticleComponent.h>
#include <particle/world/ParticleWorldConfig.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::content::RegisterContentAssets(sky::SerializationContext::Get());
    sky::particle::ParticleComponent::Reflect(sky::SerializationContext::Get());
    sky::particle::RegisterParticleAssets(sky::SerializationContext::Get());
    if (!sky::particle::RegisterParticleWorldConfig(sky::SerializationContext::Get()))
        return 1;
    return RUN_ALL_TESTS();
}
