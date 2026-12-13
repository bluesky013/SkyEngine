//
// Created on 2026/11/10.
//
#include <weather/EnvironmentFrame.h>

#include <cmath>
#include <gtest/gtest.h>
#include <limits>

#if __has_include(<weather/WeatherSession.h>) || __has_include(<framework/world/World.h>) || __has_include(<aurora/renderer/IRenderFeature.h>)
    #error Environment evaluation must remain independent of simulation and integration implementations.
#endif

using namespace sky;
using namespace sky::weather;

namespace {
    WeatherSnapshot Snapshot()
    {
        WeatherSnapshot snapshot;
        snapshot.stamp               = {Uuid::Create(), 1, 1, 0, 0};
        snapshot.state.cloudCoverage = 0.8f;
        snapshot.state.extinction    = 0.25f;
        snapshot.state.wind          = {20, 0, -10};
        snapshot.simulationSeconds   = 100.0;
        return snapshot;
    }
} // namespace

TEST(EnvironmentFrame, SelectedChannelsUseOneSnapshotWithoutMutatingAuthoring)
{
    EnvironmentSettings settings;
    settings.weather.fogExtinction = true;
    auto       snapshot            = Snapshot();
    const auto frame               = std::get<EnvironmentFrame>(EvaluateEnvironment(settings, &snapshot, 1000.0));
    EXPECT_FLOAT_EQ(frame.values.fog.extinction, 0.25f);
    EXPECT_FLOAT_EQ(frame.values.clouds.coverage, settings.values.clouds.coverage);
    EXPECT_FLOAT_EQ(frame.values.clouds.wind.x, settings.values.clouds.wind.x);
    ASSERT_TRUE(frame.source);
    EXPECT_EQ(frame.source->world, snapshot.stamp.world);
    EXPECT_DOUBLE_EQ(frame.animationSeconds, 1000.0);
    EXPECT_FLOAT_EQ(settings.values.fog.extinction, 0.f);
    settings.weather  = {true, true, true, true, true};
    const auto driven = std::get<EnvironmentFrame>(EvaluateEnvironment(settings, &snapshot, 1000.0));
    EXPECT_FLOAT_EQ(driven.values.clouds.coverage, 0.8f);
    EXPECT_FLOAT_EQ(driven.values.clouds.wind.x, 20.f);
    EXPECT_DOUBLE_EQ(driven.animationSeconds, 100.0);
    EXPECT_TRUE(driven.weatherClock);
}

TEST(EnvironmentFrame, MissingSourcePolicyAndInvalidSnapshotAreExplicit)
{
    EnvironmentSettings settings;
    settings.weather = {true, true, true, true, false};
    auto result      = EvaluateEnvironment(settings, nullptr, 7.0);
    ASSERT_TRUE(std::holds_alternative<EnvironmentFrame>(result));
    EXPECT_FALSE(std::get<EnvironmentFrame>(result).source);
    EXPECT_DOUBLE_EQ(std::get<EnvironmentFrame>(result).animationSeconds, 7.0);
    settings.weather.requireWeather = true;
    EXPECT_TRUE(std::holds_alternative<WeatherError>(EvaluateEnvironment(settings, nullptr, 7.0)));
    auto snapshot    = Snapshot();
    snapshot.stopped = true;
    EXPECT_TRUE(std::holds_alternative<WeatherError>(EvaluateEnvironment(settings, &snapshot, 7.0)));
    snapshot.stopped                = false;
    snapshot.state.extinction       = -1.f;
    settings.weather.requireWeather = false;
    EXPECT_TRUE(std::holds_alternative<WeatherError>(EvaluateEnvironment(settings, &snapshot, 7.0)));
    snapshot                  = Snapshot();
    snapshot.stamp.generation = 0;
    EXPECT_TRUE(std::holds_alternative<WeatherError>(EvaluateEnvironment(settings, &snapshot, 7.0)));
    settings.weather = {};
    EXPECT_TRUE(std::holds_alternative<EnvironmentFrame>(EvaluateEnvironment(settings, &snapshot, 7.0)));
}

TEST(EnvironmentFrame, MotionContinuesAcrossWindChangesAndPausesButReanchorsOnSeek)
{
    EnvironmentSettings settings;
    settings.values.clouds.scale = 10.f;
    settings.weather             = {true, true, true, true, true};
    auto snapshot                = Snapshot();
    snapshot.state.wind          = {10, 0, 0};
    const auto first             = std::get<EnvironmentFrame>(EvaluateEnvironment(settings, &snapshot, 0));
    snapshot.state.wind.x        = 20;
    snapshot.simulationSeconds   = 101;
    ++snapshot.stamp.revision;
    auto next = std::get<EnvironmentFrame>(EvaluateEnvironment(settings, &snapshot, 0));
    ASSERT_FALSE(ContinueEnvironmentMotion(next, first));
    EXPECT_FLOAT_EQ(next.cloudOffset.x, 101.5f);
    snapshot.paused       = true;
    snapshot.state.wind.x = 30;
    ++snapshot.stamp.revision;
    auto paused = std::get<EnvironmentFrame>(EvaluateEnvironment(settings, &snapshot, 9000));
    ASSERT_FALSE(ContinueEnvironmentMotion(paused, next));
    EXPECT_FLOAT_EQ(paused.cloudOffset.x, next.cloudOffset.x);
    snapshot.simulationSeconds = 2;
    ++snapshot.stamp.clockRevision;
    ++snapshot.stamp.revision;
    auto sought = std::get<EnvironmentFrame>(EvaluateEnvironment(settings, &snapshot, 9001));
    ASSERT_FALSE(ContinueEnvironmentMotion(sought, paused));
    EXPECT_FLOAT_EQ(sought.cloudOffset.x, 6.f);
    auto       stale    = next;
    const auto original = stale.cloudOffset;
    EXPECT_TRUE(ContinueEnvironmentMotion(stale, paused));
    EXPECT_FLOAT_EQ(stale.cloudOffset.x, original.x);
}

TEST(EnvironmentFrame, ExtremeFiniteHostTimeAndPhaseWrappingRemainBounded)
{
    EnvironmentSettings settings;
    settings.values.clouds.scale = 1.f;
    settings.values.clouds.wind  = {10000, 0, -10000};
    auto result                  = EvaluateEnvironment(settings, nullptr, std::numeric_limits<double>::max());
    ASSERT_TRUE(std::holds_alternative<EnvironmentFrame>(result));
    EXPECT_FALSE(ValidateEnvironmentFrame(std::get<EnvironmentFrame>(result)));
    auto previous         = std::get<EnvironmentFrame>(EvaluateEnvironment(settings, nullptr, 1.0));
    auto next             = previous;
    next.animationSeconds = 2.0;
    ASSERT_FALSE(ContinueEnvironmentMotion(next, previous));
    EXPECT_NEAR(next.cloudOffset.x, std::fmod(20000.f, 4096.f), 0.001f);
    next.cloudOffset.x = 4096.f;
    EXPECT_TRUE(ValidateEnvironmentFrame(next));
}

TEST(EnvironmentFrame, CelestialDayClockAndPhysicalBudgetsAreExplicit)
{
    EnvironmentSettings s;
    s.celestial.enabled  = true;
    s.celestial.latitude = 0.f;
    auto noon            = std::get<EnvironmentFrame>(EvaluateEnvironment(s, nullptr, 0));
    EXPECT_NEAR(noon.celestial.sunDirection.y, 1.f, 0.00001f);
    EXPECT_GT(noon.celestial.sunRadiance.x, 0.f);
    s.celestial.hour = 0.f;
    auto midnight    = std::get<EnvironmentFrame>(EvaluateEnvironment(s, nullptr, 0));
    EXPECT_NEAR(midnight.celestial.sunDirection.y, -1.f, 0.00001f);
    EXPECT_FLOAT_EQ(midnight.celestial.sunRadiance.x, 0.f);
    EXPECT_GT(midnight.celestial.moonRadiance.x, 0.f);
    s.celestial.weatherClock = true;
    s.weather.requireWeather = true;
    EXPECT_TRUE(UsesWeather(s));
    EXPECT_TRUE(std::holds_alternative<WeatherError>(EvaluateEnvironment(s, nullptr, 0)));
    WeatherSnapshot snapshot;
    snapshot.stamp            = {Uuid::Create(), 1, 1, 0, 0};
    snapshot.daySeconds       = 120;
    snapshot.secondsWithinDay = 60;
    auto driven               = std::get<EnvironmentFrame>(EvaluateEnvironment(s, &snapshot, 999));
    EXPECT_NEAR(driven.celestial.sunDirection.y, 1.f, 0.00001f);
    snapshot.paused = true;
    auto paused     = std::get<EnvironmentFrame>(EvaluateEnvironment(s, &snapshot, 1000));
    EXPECT_EQ(paused.celestial.sunDirection, driven.celestial.sunDirection);
    snapshot.secondsWithinDay = 120;
    EXPECT_TRUE(std::holds_alternative<WeatherError>(EvaluateEnvironment(s, &snapshot, 0)));
    snapshot.secondsWithinDay = 0;
    EXPECT_GT(std::get<EnvironmentFrame>(EvaluateEnvironment(s, &snapshot, 0)).celestial.moonRadiance.x, 0.f);
    s.values.physical.steps = 96;
    EXPECT_FALSE(ValidateEnvironment(s));
    s.values.physical.steps = 97;
    EXPECT_TRUE(ValidateEnvironment(s));
    s.values.physical.steps     = 8;
    s.values.physical.fogAlbedo = 1.1f;
    EXPECT_TRUE(ValidateEnvironment(s));
}

TEST(EnvironmentFrame, LuxIsBeamIlluminanceIndependentOfColorMagnitude)
{
    CelestialSettings settings;
    settings.enabled       = true;
    settings.latitude      = 0;
    settings.unit          = CelestialLightUnit::LUX;
    settings.sunIntensity  = 120000.f;
    settings.moonIntensity = .25f;
    const auto beam        = std::get<CelestialFrame>(EvaluateCelestial(settings, nullptr));
    EXPECT_EQ(beam.unit, CelestialLightUnit::LUX);
    const auto luminance = [](const Vector3 &v) { return v.x * .2126f + v.y * .7152f + v.z * .0722f; };
    EXPECT_NEAR(luminance(beam.sunRadiance), 120000.f, .02f);
    settings.sunColor *= .1f;
    const auto tinted = std::get<CelestialFrame>(EvaluateCelestial(settings, nullptr));
    EXPECT_NEAR(tinted.sunRadiance.x, beam.sunRadiance.x, .02f);
    EXPECT_NEAR(tinted.sunRadiance.y, beam.sunRadiance.y, .02f);
    settings.hour    = 0;
    const auto night = std::get<CelestialFrame>(EvaluateCelestial(settings, nullptr));
    EXPECT_LT(night.sunDirection.y, 0.f);
    EXPECT_NEAR(luminance(night.sunRadiance), 120000.f, .02f);
    EXPECT_NEAR(luminance(night.moonRadiance), .25f, .000001f);
    settings.hour     = 18.f;
    const auto sunset = std::get<CelestialFrame>(EvaluateCelestial(settings, nullptr));
    EXPECT_NEAR(luminance(sunset.sunRadiance), 120000.f, .02f);
    settings.hour     = 12;
    settings.sunColor = {0, 0, std::numeric_limits<float>::denorm_min()};
    const auto small  = std::get<CelestialFrame>(EvaluateCelestial(settings, nullptr));
    EXPECT_FALSE(ValidateCelestialFrame(small));
    EXPECT_NEAR(luminance(small.sunRadiance), 120000.f, .02f);
    settings.unit = CelestialLightUnit::LEGACY_RELATIVE;
    EXPECT_TRUE(ValidateCelestial(settings));
    settings.sunIntensity = 10;
    for (auto value : {static_cast<uint32_t>(CelestialLightUnit::END), UINT32_MAX}) {
        settings.unit = static_cast<CelestialLightUnit>(value);
        EXPECT_TRUE(ValidateCelestial(settings));
        auto invalid = beam;
        invalid.unit = settings.unit;
        EXPECT_TRUE(ValidateCelestialFrame(invalid));
    }
}
