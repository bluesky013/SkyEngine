//
// Created on 2026/11/11.
//
#include <weather/Precipitation.h>

#include <gtest/gtest.h>
#include <limits>

#if __has_include(<particle/ParticleInputs.h>) || __has_include(<framework/world/World.h>) || __has_include(<weather/WeatherSession.h>)
    #error Weather mapping must remain independent of consumer and host implementations.
#endif

using namespace sky;
using namespace sky::weather;

TEST(Precipitation, MapsRainSnowExposureWindAndPauseWithoutMutatingSource)
{
    WeatherSnapshot snapshot;
    snapshot.stamp          = {Uuid::Create(), 1, 7, 3, 2};
    snapshot.state.rainRate = 20;
    snapshot.state.snowRate = 5;
    snapshot.state.wind     = {4, 0, -2};
    snapshot.paused         = true;
    PrecipitationSettings settings;
    settings.referenceRate = 10.f;
    settings.exposure      = 0.25f;
    settings.windInfluence = 0.5f;
    const auto rain        = std::get<PrecipitationFrame>(EvaluatePrecipitation(settings, snapshot));
    EXPECT_FLOAT_EQ(rain.rateScale, 2.f);
    EXPECT_FLOAT_EQ(rain.exposure, 0.25f);
    EXPECT_FLOAT_EQ(rain.advectionVelocity.x, 2.f);
    EXPECT_TRUE(rain.paused);
    EXPECT_EQ(rain.source.revision, 7u);
    settings.snow        = true;
    settings.followPause = false;
    const auto snow      = std::get<PrecipitationFrame>(EvaluatePrecipitation(settings, snapshot));
    EXPECT_FLOAT_EQ(snow.rateScale, 0.5f);
    EXPECT_FALSE(snow.paused);
    EXPECT_FLOAT_EQ(snapshot.state.rainRate, 20.f);
}

TEST(Precipitation, RejectsInvalidSettingsStoppedSourcesAndUnboundedMultipliers)
{
    WeatherSnapshot snapshot;
    snapshot.stamp = {Uuid::Create(), 1, 1, 0, 0};
    PrecipitationSettings settings;
    settings.referenceRate = 0.f;
    EXPECT_TRUE(ValidatePrecipitation(settings));
    settings.referenceRate  = 0.001f;
    snapshot.state.rainRate = 1000.f;
    EXPECT_TRUE(std::holds_alternative<WeatherError>(EvaluatePrecipitation(settings, snapshot)));
    settings.referenceRate = 10.f;
    snapshot.stopped       = true;
    EXPECT_TRUE(std::holds_alternative<WeatherError>(EvaluatePrecipitation(settings, snapshot)));
    snapshot.stopped          = false;
    snapshot.stamp.generation = 0;
    EXPECT_TRUE(std::holds_alternative<WeatherError>(EvaluatePrecipitation(settings, snapshot)));
    settings.exposure = std::numeric_limits<float>::quiet_NaN();
    EXPECT_TRUE(ValidatePrecipitation(settings));
}

TEST(Precipitation, WindMappingPreservesPhysicalVelocityIndependentlyOfConsumers)
{
    WeatherSnapshot snapshot;
    snapshot.stamp      = {Uuid::Create(), 1, 1, 0, 0};
    snapshot.state.wind = {2000.f, 0.f, -2000.f};
    PrecipitationSettings settings;
    settings.windInfluence = 6.f;
    ASSERT_FALSE(ValidateWeatherState(snapshot.state));
    ASSERT_FALSE(ValidatePrecipitation(settings));
    const auto mapped = EvaluatePrecipitation(settings, snapshot);
    ASSERT_TRUE(std::holds_alternative<PrecipitationFrame>(mapped));
    const auto &frame = std::get<PrecipitationFrame>(mapped);
    EXPECT_FLOAT_EQ(frame.advectionVelocity.x, 12000.f);
    EXPECT_FLOAT_EQ(frame.advectionVelocity.z, -12000.f);
    EXPECT_FLOAT_EQ(snapshot.state.wind.x, 2000.f);
    EXPECT_FLOAT_EQ(settings.windInfluence, 6.f);
}
