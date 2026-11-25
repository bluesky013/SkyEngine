//
// Created on 2026/11/10.
//

#include <weather/WeatherTypes.h>

#include <gtest/gtest.h>

using namespace sky::weather;

TEST(WeatherInterface, SharedValidationAndEvaluationDoNotRequireSessionImplementation)
{
    WeatherConfig config;
    ASSERT_FALSE(ValidateWeatherConfig(config));
    config.stepSeconds = 0.0;
    EXPECT_TRUE(ValidateWeatherConfig(config));
    WeatherCheckpoint checkpoint;
    checkpoint.target.rainRate    = 1.f;
    checkpoint.transitionDuration = 2.0;
    checkpoint.simulationSeconds  = 1.0;
    ASSERT_FALSE(ValidateWeatherCheckpoint(checkpoint));
    EXPECT_FLOAT_EQ(EvaluateWeather(checkpoint).rainRate, 0.5f);
    checkpoint.timeDebt = -1.0;
    EXPECT_TRUE(ValidateWeatherCheckpoint(checkpoint));
}
