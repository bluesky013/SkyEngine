//
// Created on 2026/12/06.
//

#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/pipeline/SceneTsaa.h>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>

using namespace sky;
using namespace sky::aurora;

TEST(SceneTsaaTest, SettingsRejectNonfiniteAndBoundaryValuesWithoutMutation)
{
    SceneTsaaSettings value;
    const auto        original = value;
    for (float invalid : {-1.f, 2.f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        EXPECT_FALSE(value.SetHistoryWeight(invalid));
        EXPECT_FALSE(value.SetSharpen(invalid));
        EXPECT_EQ(value, original);
    }
    EXPECT_FALSE(value.SetVarianceGamma(0));
    EXPECT_FALSE(value.SetVarianceGamma(2.01f));
    EXPECT_FALSE(value.SetMode(SceneTsaaMode::END));
    EXPECT_FALSE(value.SetMode(static_cast<SceneTsaaMode>(UINT32_MAX)));
    EXPECT_FALSE(value.SetDebug(SceneTsaaDebug::END));
    EXPECT_EQ(value, original);
    EXPECT_TRUE(value.SetMode(SceneTsaaMode::TSAA));
    EXPECT_TRUE(value.SetHistoryWeight(.97f));
    EXPECT_TRUE(value.SetVarianceGamma(2));
    EXPECT_TRUE(value.SetSharpen(1));
    EXPECT_TRUE(value.SetDebug(SceneTsaaDebug::REJECTION_REASON));
    EXPECT_FALSE(ValidateSceneTsaa(value));
}

TEST(SceneTsaaTest, LegacyInputIsDisabledAndTsaaRequiresHdrAndConservativeVisibility)
{
    auto              feature = CreateSceneRenderFeature(Name("scene"));
    SceneViewSettings settings;
    EXPECT_EQ(settings.tsaa.mode, SceneTsaaMode::NONE);
    EXPECT_FALSE(feature->Validate(SceneViewInput(Name("scene"), {0, 1}, settings)));
    settings.tsaa.mode = SceneTsaaMode::TSAA;
    EXPECT_TRUE(feature->Validate(SceneViewInput(Name("scene"), {0, 1}, settings)));
    settings.hdr = 1;
    auto input   = SceneViewInput(Name("scene"), {0, 1}, settings);
    EXPECT_TRUE(input.conservativeRasterVisibility);
    EXPECT_FALSE(feature->Validate(input));
    input.conservativeRasterVisibility = false;
    EXPECT_TRUE(feature->Validate(input));
}

TEST(SceneTsaaTest, HaltonCycleIsBoundedDeterministicAndIndependentOfFrameCounter)
{
    const auto first = SceneTsaaJitter(0);
    EXPECT_FLOAT_EQ(first.x, 0);
    EXPECT_NEAR(first.y, -1.f / 6.f, 1e-7f);
    for (uint32_t i = 0; i < 8; ++i) {
        const auto a = SceneTsaaJitter(i), b = SceneTsaaJitter(i + 8);
        EXPECT_EQ(a.x, b.x);
        EXPECT_EQ(a.y, b.y);
        EXPECT_LT(std::abs(a.x), .5f);
        EXPECT_LT(std::abs(a.y), .5f);
    }
}

TEST(SceneTsaaTest, ProjectionOffsetIsInTopLeftPixelsForPerspectiveAndOrthographic)
{
    for (bool perspective : {false, true}) {
        auto projection = RenderIdentityMatrix();
        if (perspective) {
            projection.v[11] = 1;
            projection.v[15] = 0;
        }
        const Vector4  point{.2f, -.1f, 2.f, 1};
        const Vector2  jitter{.25f, -.375f};
        const Extent2D extent{1920, 1080};
        const auto     original = projection * point;
        const auto     shifted  = SceneTsaaProjection(projection, jitter, extent) * point;
        EXPECT_NEAR((shifted.x / shifted.w - original.x / original.w) * .5f * extent.width, jitter.x, 1e-4f);
        EXPECT_NEAR((shifted.y / shifted.w - original.y / original.w) * -.5f * extent.height, jitter.y, 1e-4f);
        EXPECT_EQ(projection.v[12], 0);
        EXPECT_EQ(projection.v[13], 0);
    }
}
