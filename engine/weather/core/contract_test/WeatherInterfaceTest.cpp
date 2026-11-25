//
// Created on 2026/11/10.
//

#include <weather/EnvironmentSettings.h>
#include <weather/WeatherSnapshot.h>

#include <array>
#include <gtest/gtest.h>
#include <limits>

#if __has_include(<weather/WeatherSession.h>) || __has_include(<framework/world/World.h>) || __has_include(<aurora/renderer/IRenderFeature.h>)
    #error A value-only Weather consumer must not inherit simulation or rendering integration.
#endif

using namespace sky;
using namespace sky::weather;

TEST(WeatherInterface, AuthoredSnapshotSamplesWithoutSimulation)
{
    WeatherSnapshot snapshot;
    snapshot.state.wind     = {1.f, -2.f, 3.f};
    snapshot.state.rainRate = 0.25f;
    snapshot.stamp.revision = 7;
    ASSERT_FALSE(ValidateWeatherState(snapshot.state));
    WeatherState sample;
    ASSERT_FALSE(snapshot.Sample({10.f, 0.f, -10.f}, sample));
    EXPECT_FLOAT_EQ(sample.rainRate, 0.25f);
    std::array<Vector3, 2>      positions{{{}, {20.f, 10.f, -30.f}}};
    std::array<WeatherState, 2> samples;
    ASSERT_FALSE(snapshot.SampleBatch(positions, samples));
    EXPECT_FLOAT_EQ(samples[1].wind.y, -2.f);
    EXPECT_EQ(snapshot.stamp.revision, 7u);
}

TEST(WeatherInterface, InvalidStaticInputsPreserveSampleOutput)
{
    WeatherSnapshot snapshot;
    WeatherState    previous;
    previous.rainRate = 2.f;
    EXPECT_TRUE(snapshot.Sample({std::numeric_limits<float>::infinity(), 0.f, 0.f}, previous));
    EXPECT_FLOAT_EQ(previous.rainRate, 2.f);
    snapshot.state.extinction = -1.f;
    EXPECT_TRUE(ValidateWeatherState(snapshot.state));
}

TEST(WeatherInterface, StaticEnvironmentValidationNeedsOnlyCore)
{
    EnvironmentSettings settings;
    EXPECT_FALSE(ValidateEnvironment(settings));
    settings.values.clouds.coverage = 1.f;
    EXPECT_FALSE(ValidateEnvironment(settings));
    settings.values.fog.scaleHeight = 0.f;
    EXPECT_TRUE(ValidateEnvironment(settings));
    settings.values.fog.scaleHeight = 100.f;
    settings.values.sky.zenith.x    = std::numeric_limits<float>::infinity();
    EXPECT_TRUE(ValidateEnvironment(settings));
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
