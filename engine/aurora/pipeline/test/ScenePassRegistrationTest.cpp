//
// Created on 2026/11/26.
//

#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/RenderCommands.h>
#include <gtest/gtest.h>
#include <variant>

using namespace sky;
using namespace sky::aurora;

TEST(ScenePassRegistrationTest, InvalidIdAndQualityPreserveExistingCommands)
{
    FramePacket packet;
    packet.featureCommands.push_back(SetRenderFeatureEnabled{{7, 1}, false});

    const auto invalidId = RegisterScenePass(packet, {});
    ASSERT_TRUE(invalidId);
    EXPECT_EQ(invalidId->code, RendererErrorCode::INVALID_ARGUMENT);
    ASSERT_EQ(packet.featureCommands.size(), 1u);

    SceneEnvironmentQuality quality;
    quality.medium.resolutionDivisor = 0;
    const auto invalidQuality        = RegisterScenePass(packet, {3, 1}, {}, {}, quality);
    ASSERT_TRUE(invalidQuality);
    EXPECT_EQ(invalidQuality->code, RendererErrorCode::INVALID_ARGUMENT);
    ASSERT_EQ(packet.featureCommands.size(), 1u);
    const auto *existing = std::get_if<SetRenderFeatureEnabled>(&packet.featureCommands.front());
    ASSERT_NE(existing, nullptr);
    EXPECT_EQ(existing->id, (RenderFeatureId{7, 1}));
    EXPECT_FALSE(existing->enabled);
}

TEST(ScenePassRegistrationTest, BothOverloadsAppendOwnedSceneFeature)
{
    for (const bool explicitQuality : {false, true}) {
        SCOPED_TRACE(explicitQuality ? "explicit quality" : "default quality");
        FramePacket packet;
        packet.featureCommands.push_back(SetRenderFeatureEnabled{{7, 1}, false});
        SceneEnvironmentQuality quality;
        quality.medium.resolutionDivisor = 2;
        const RenderFeatureId id{3, 1};
        const auto            error = explicitQuality ? RegisterScenePass(packet, id, {}, {}, quality) : RegisterScenePass(packet, id);
        ASSERT_FALSE(error);
        ASSERT_EQ(packet.featureCommands.size(), 2u);
        const auto *existing = std::get_if<SetRenderFeatureEnabled>(&packet.featureCommands.front());
        ASSERT_NE(existing, nullptr);
        EXPECT_EQ(existing->id, (RenderFeatureId{7, 1}));
        EXPECT_FALSE(existing->enabled);
        const auto *registration = std::get_if<RegisterRenderFeature>(&packet.featureCommands.back());
        ASSERT_NE(registration, nullptr);
        EXPECT_EQ(registration->id, id);
        EXPECT_EQ(registration->name, Name("aurora.scene"));
        ASSERT_NE(registration->feature, nullptr);
        EXPECT_EQ(registration->feature->GetName(), registration->name);
    }
}
