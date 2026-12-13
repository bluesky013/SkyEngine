#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/world/ParticleWorldConfig.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::particle::RegisterParticleAssets(sky::SerializationContext::Get());
    if (!sky::particle::RegisterParticleWorldConfig(sky::SerializationContext::Get()))
        return 1;
    sky::particle::RegisterParticleAuthoringTypes(sky::SerializationContext::Get());
    return RUN_ALL_TESTS();
}
