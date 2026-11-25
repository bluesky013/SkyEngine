//
// Created on 2026/11/10.
//
#include <weather/render/EnvironmentRenderFeature.h>

#include "EnvironmentPayload.h"

#include <cmath>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>

#if __has_include(<weather/WeatherSession.h>) || __has_include(<framework/world/World.h>)
    #error Weather rendering must not inherit simulation host or World headers.
#endif

using namespace sky;
using namespace sky::weather;

TEST(Environment, DiffuseSkyIsFiniteLinearAndDarkWithoutIncidentLight)
{
    aurora::SceneHeightFog medium;
    auto                  &v = medium.volume;
    v.steps                  = 32;
    v.rayleigh               = {0.0000058f, 0.0000135f, 0.0000331f};
    v.mieScattering          = 0.000003f;
    EXPECT_EQ(aurora::EvaluateSceneSkyRadiance(medium, {0, 100, 0}), Vector3{});
    v.sunRadiance  = {10, 10, 10};
    const auto sky = aurora::EvaluateSceneSkyRadiance(medium, {0, 100, 0});
    v.sunRadiance *= 2.f;
    const auto twice = aurora::EvaluateSceneSkyRadiance(medium, {0, 100, 0});
    for (uint32_t i = 0; i < 3; ++i) {
        EXPECT_TRUE(std::isfinite(sky[i]));
        EXPECT_GT(sky[i], 0.f);
        EXPECT_NEAR(twice[i], sky[i] * 2.f, 0.00001f);
    }
    v.rayleigh      = {};
    v.mieScattering = 0.f;
    EXPECT_EQ(aurora::EvaluateSceneSkyRadiance(medium, {0, 100, 0}), Vector3{});
}

TEST(Environment, FrozenPayloadRejectsMalformedFlagsAndInvalidValues)
{
    EnvironmentSettings settings;
    settings.values.fog.extinction = 0.2f;
    auto encoded                   = EncodeEnvironment(settings, {0, 1}, std::numeric_limits<double>::max());
    ASSERT_TRUE(std::holds_alternative<aurora::FrameExtensionPayload>(encoded));
    auto                     payload = std::get<aurora::FrameExtensionPayload>(encoded);
    EnvironmentRenderFeature feature;
    ASSERT_FALSE(feature.Validate(payload));
    settings.values.fog.extinction = 9.f;
    auto medium                    = feature.DescribeMedium(payload);
    EXPECT_FLOAT_EQ(std::get<std::optional<aurora::SceneHeightFog>>(medium)->extinction, 0.2f);
    uint32_t invalid = 2;
    std::memcpy(payload.bytes.data() + sizeof(uint32_t), &invalid, sizeof(invalid));
    EXPECT_TRUE(feature.Validate(payload));
    payload.bytes.pop_back();
    EXPECT_TRUE(feature.Validate(payload));
    settings.values.clouds.coverage = std::numeric_limits<float>::quiet_NaN();
    EXPECT_TRUE(ValidateEnvironment(settings));
}

TEST(Environment, LuxPayloadConvertsOnlyAtRendererBoundary)
{
    EnvironmentSettings settings;
    settings.celestial.enabled      = true;
    settings.celestial.latitude     = 0;
    settings.celestial.unit         = CelestialLightUnit::LUX;
    settings.celestial.sunColor     = {1, 1, 1};
    settings.celestial.sunIntensity = 120000;
    const auto encoded              = EncodeEnvironment(settings, {0, 1}, 0);
    ASSERT_TRUE(std::holds_alternative<aurora::FrameExtensionPayload>(encoded));
    const auto &payload = std::get<aurora::FrameExtensionPayload>(encoded);
    const auto  frame   = std::get<EnvironmentFrame>(DecodeEnvironmentFrame(payload));
    EXPECT_EQ(frame.celestial.unit, CelestialLightUnit::LUX);
    EXPECT_FLOAT_EQ(frame.celestial.sunRadiance.x, 120000.f);
    const auto described = EnvironmentRenderFeature{}.DescribeMedium(payload);
    ASSERT_TRUE(std::holds_alternative<std::optional<aurora::SceneHeightFog>>(described));
    const auto &medium = *std::get<std::optional<aurora::SceneHeightFog>>(described);
    EXPECT_FLOAT_EQ(medium.volume.sunRadiance.x, 120000.f / aurora::PHYSICAL_LUMINANCE_SCALE);
    EXPECT_FALSE(aurora::ValidateSceneHeightFog(medium));
}

TEST(Environment, HeightIntegralMatchesCrossingAndHorizontalLimits)
{
    aurora::SceneHeightFog fog;
    fog.extinction  = 0.1f;
    fog.scaleHeight = 10.f;
    ASSERT_FALSE(aurora::ValidateSceneHeightFog(fog));
    EXPECT_NEAR(aurora::HeightFogTransmittance(fog, {0, -10, 0}, {10, -10, 0}), std::exp(-std::exp(1.f)), 1e-6f);
    EXPECT_NEAR(aurora::HeightFogTransmittance(fog, {0, 10, 0}, {10, 10, 0}), std::exp(-std::exp(-1.f)), 1e-6f);
    const float expected = std::exp(-(std::exp(1.f) - std::exp(-1.f)));
    EXPECT_NEAR(aurora::HeightFogTransmittance(fog, {0, -10, 0}, {0, 10, 0}), expected, 1e-6f);
    EXPECT_NEAR(aurora::HeightFogTransmittance(fog, {0, 10, 0}, {0, -10, 0}), expected, 1e-6f);
    fog.maxDistance = 1.f;
    EXPECT_NEAR(aurora::HeightFogTransmittance(fog, {}, {100, 0, 0}), std::exp(-0.1f), 1e-6f);
    fog.extinction = -1.f;
    EXPECT_TRUE(aurora::ValidateSceneHeightFog(fog));
}

TEST(Environment, HeightFogMatchesUeCentimeterExp2Integral)
{
    constexpr double       ln2 = 0.6931471805599453;
    aurora::SceneHeightFog fog;
    fog.extinction  = static_cast<float>(0.0436 * 0.1 * ln2 * ln2);
    fog.baseHeight  = -68.5f;
    fog.scaleHeight = static_cast<float>(1.0 / (0.2 * 0.1 * ln2));
    for (const Vector3 endpoint : {Vector3{1000, 7, 0}, Vector3{1000, 107, 0}, Vector3{1000, -93, 0}}) {
        const double dzCm          = (endpoint.y - 7.0) * 100.0;
        const double lengthCm      = std::sqrt(double(endpoint.x) * endpoint.x * 10000.0 + dzCm * dzCm);
        const double falloff       = 0.2 / 1000.0 * dzCm;
        const double integral      = std::abs(falloff) < 1e-8 ? ln2 : (1.0 - std::exp2(-falloff)) / falloff;
        const double originDensity = 0.0436 / 1000.0 * std::exp2(-0.2 / 1000.0 * (700.0 + 6850.0));
        const double expected      = std::exp2(-originDensity * integral * lengthCm);
        EXPECT_NEAR(aurora::HeightFogTransmittance(fog, {0, 7, 0}, endpoint), expected, 2e-6);
    }
    EXPECT_TRUE(std::isfinite(aurora::HeightFogTransmittance(fog, {0, -1.e6f, 0}, {1, -1.e6f, 0})));
    EXPECT_LT(aurora::HeightFogTransmittance(fog, {0, -1.e6f, 0}, {1, -1.e6f, 0}), 1e-30f);
    fog.extinction = 0;
    EXPECT_EQ(aurora::HeightFogTransmittance(fog, {0, -1.e6f, 0}, {1, -1.e6f, 0}), 1.f);
}

TEST(Environment, HeightFogLightingControlsRoundTripAndValidate)
{
    EnvironmentSettings settings;
    settings.values.fog.directionalExponent      = 8;
    settings.values.fog.directionalStartDistance = 250;
    settings.values.physical.volumetricFog       = true;
    const auto encoded                           = EncodeEnvironment(settings, {0, 1}, 0);
    ASSERT_TRUE(std::holds_alternative<aurora::FrameExtensionPayload>(encoded));
    const auto described = EnvironmentRenderFeature{}.DescribeMedium(std::get<aurora::FrameExtensionPayload>(encoded));
    ASSERT_TRUE(std::holds_alternative<std::optional<aurora::SceneHeightFog>>(described));
    const auto &medium = *std::get<std::optional<aurora::SceneHeightFog>>(described);
    const auto  packed = aurora::PackSceneMedium(medium);
    EXPECT_EQ(packed[10].w, 1.f);
    EXPECT_EQ(packed[12].w, 8.f);
    EXPECT_EQ(packed[13].w, 250.f);
    auto           malformed = std::get<aurora::FrameExtensionPayload>(encoded);
    constexpr auto flagOffset =
        offsetof(EnvironmentPayload, values) + offsetof(EnvironmentValues, physical) + offsetof(PhysicalEnvironmentSettings, volumetricFog);
    std::memset(malformed.bytes.data() + flagOffset, 2, sizeof(bool));
    EXPECT_TRUE(std::holds_alternative<aurora::RendererError>(DecodeEnvironment(malformed)));
    settings.values.fog.directionalExponent = std::numeric_limits<float>::quiet_NaN();
    EXPECT_TRUE(ValidateEnvironment(settings));
    settings.values.fog.directionalExponent      = 4;
    settings.values.fog.directionalStartDistance = -1;
    EXPECT_TRUE(ValidateEnvironment(settings));
}

TEST(Environment, SourceStampAndClockSurviveEncodingAndMalformedFlagsFail)
{
    EnvironmentSettings settings;
    settings.weather = {true, true, true, true, true};
    WeatherSnapshot snapshot;
    snapshot.stamp             = {Uuid::Create(), 2, 3, 4, 5};
    snapshot.simulationSeconds = 7;
    snapshot.state.wind        = {3, 0, -4};
    snapshot.state.extinction  = 0.7f;
    auto frame                 = std::get<EnvironmentFrame>(EvaluateEnvironment(settings, &snapshot, 200));
    auto encoded               = EncodeEnvironment(frame, {0, 1});
    ASSERT_TRUE(std::holds_alternative<aurora::FrameExtensionPayload>(encoded));
    auto       payload  = std::get<aurora::FrameExtensionPayload>(encoded);
    const auto restored = std::get<EnvironmentFrame>(DecodeEnvironmentFrame(payload));
    ASSERT_TRUE(restored.source);
    EXPECT_EQ(restored.source->world, snapshot.stamp.world);
    EXPECT_EQ(restored.source->generation, 2u);
    EXPECT_EQ(restored.source->revision, 3u);
    EXPECT_EQ(restored.source->tick, 4u);
    EXPECT_EQ(restored.source->clockRevision, 5u);
    EXPECT_DOUBLE_EQ(restored.animationSeconds, 7.0);
    EXPECT_TRUE(restored.weatherClock);
    for (auto offset : {offsetof(EnvironmentPayload, hasSource), offsetof(EnvironmentPayload, weatherClock)}) {
        auto     invalid = payload;
        uint32_t flag    = 2;
        std::memcpy(invalid.bytes.data() + offset, &flag, sizeof(flag));
        EXPECT_TRUE(std::holds_alternative<aurora::RendererError>(DecodeEnvironmentFrame(invalid)));
    }
    frame.source.reset();
    EXPECT_TRUE(std::holds_alternative<aurora::RendererError>(EncodeEnvironment(frame, {0, 1})));
}

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

TEST(Environment, PhysicalPayloadFreezesCoefficientsAndRejectsMalformedBudgets)
{
    EnvironmentSettings settings;
    settings.values.physical.steps             = 32;
    settings.values.physical.atmosphereDensity = 2.f;
    settings.celestial.enabled                 = true;
    settings.celestial.latitude                = 0.f;
    auto encoded                               = EncodeEnvironment(settings, {0, 1}, 0.0);
    ASSERT_TRUE(std::holds_alternative<aurora::FrameExtensionPayload>(encoded));
    auto                     payload = std::get<aurora::FrameExtensionPayload>(encoded);
    EnvironmentRenderFeature feature;
    auto                     described = feature.DescribeMedium(payload);
    ASSERT_TRUE(std::holds_alternative<std::optional<aurora::SceneHeightFog>>(described));
    const auto &medium = *std::get<std::optional<aurora::SceneHeightFog>>(described);
    EXPECT_FALSE(aurora::ValidateSceneHeightFog(medium));
    EXPECT_EQ(medium.volume.steps, 32u);
    EXPECT_FLOAT_EQ(medium.volume.rayleigh.x, settings.values.physical.rayleigh.x * 2.f);
    EXPECT_NEAR(medium.volume.sunDirection.y, 1.f, 0.00001f);
    const auto packed = aurora::PackSceneMedium(medium);
    EXPECT_FLOAT_EQ(packed[2].z, 32.f);
    EXPECT_FLOAT_EQ(packed[8].x, 10.f);
    EnvironmentPayload wire;
    std::memcpy(&wire, payload.bytes.data(), sizeof(wire));
    wire.values.physical.steps = 97;
    std::memcpy(payload.bytes.data(), &wire, sizeof(wire));
    EXPECT_TRUE(feature.Validate(payload));
    wire.values.physical.steps  = 8;
    wire.celestial.sunDirection = {0, 0, 0};
    std::memcpy(payload.bytes.data(), &wire, sizeof(wire));
    EXPECT_TRUE(feature.Validate(payload));
}
