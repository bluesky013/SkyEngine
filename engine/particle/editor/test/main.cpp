#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/world/ParticleWorldConfig.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    if (!sky::particle::RegisterParticleAssets(sky::SerializationContext::Get()))
        return 1;
    if (!sky::particle::RegisterParticleWorldConfig(sky::SerializationContext::Get()))
        return 1;
    return RUN_ALL_TESTS();
}
