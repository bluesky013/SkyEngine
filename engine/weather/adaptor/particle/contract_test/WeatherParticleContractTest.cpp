//
// Created on 2026/11/11.
//
#include <weather/particle/WeatherParticleInputs.h>

#include <gtest/gtest.h>

#if __has_include(<particle/world/ParticleSystem.h>) || __has_include(<weather/WeatherSession.h>) || __has_include(<aurora/renderer/IRenderFeature.h>)
    #error The Weather Particle bridge must not inherit World simulation or renderer implementations.
#endif

TEST(WeatherParticleContract, EmptyBatchRequiresNoWeatherServiceAndInvalidWorldPreservesOutput)
{
    sky::weather::WeatherParticleInputs               provider;
    std::vector<sky::particle::ParticleInstanceInput> output(1);
    std::string                                       error;
    EXPECT_FALSE(provider.Evaluate({}, {}, output, error));
    EXPECT_EQ(output.size(), 1u);
    EXPECT_TRUE(provider.Evaluate(sky::Uuid::Create(), {}, output, error));
    EXPECT_TRUE(output.empty());
    EXPECT_TRUE(error.empty());
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
