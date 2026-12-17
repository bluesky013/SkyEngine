#include "FrameFeatureTestSupport.h"

#include "frame/ViewportMapping.h"
#include "graph/FrameFeatureRegistry.h"
#include "graph/PreparedRaster.h"

#include <core/math/MathUtil.h>
#include <gtest/gtest.h>

#include <array>
#include <memory>
#include <vector>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::test;

TEST(FrameFeatureRegistryTest, DisableStopsBorrowersAndRetirementWaitsForTheFinalLease)
{
    FrameFeatureRegistry              registry;
    auto                              counters = std::make_shared<FeatureCounters>();
    auto                              feature  = std::make_shared<CountingFeature>(counters);
    std::weak_ptr<IFrameGraphFeature> lifetime = feature;
    FramePacket                       packet;
    packet.featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::move(feature)});
    ASSERT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    auto borrowers = registry.Snapshot();
    packet.featureCommands.push_back(SetRenderFeatureEnabled{{0, 1}, false});
    ASSERT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    EXPECT_FALSE(borrowers.front().CanBuild());
    EXPECT_TRUE(registry.Snapshot().empty());
    packet.featureCommands.push_back(SetRenderFeatureEnabled{{0, 1}, true});
    ASSERT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    EXPECT_FALSE(borrowers.front().CanBuild());
    EXPECT_TRUE(registry.Snapshot().front().CanBuild());
    packet.featureCommands.push_back(RetireRenderFeature{{0, 1}});
    ASSERT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    EXPECT_TRUE(registry.CollectRetired().empty());
    EXPECT_FALSE(lifetime.expired());
    EXPECT_EQ(counters->retired, 0u);
    borrowers.clear();
    EXPECT_EQ(registry.CollectRetired(), (std::vector<RenderFeatureId>{{0, 1}}));
    EXPECT_TRUE(lifetime.expired());
    EXPECT_EQ(counters->retired, 1u);
    packet.featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::make_shared<CountingFeature>(counters)});
    EXPECT_TRUE(registry.Validate(packet));
    std::get<RegisterRenderFeature>(packet.featureCommands.front()).id.generation = 2;
    EXPECT_FALSE(registry.Validate(packet));
}

TEST(FrameFeatureRegistryTest, InvalidSecondCommandDoesNotPartiallyRegisterTheFirst)
{
    FrameFeatureRegistry registry;
    FramePacket          packet;
    auto                 counters = std::make_shared<FeatureCounters>();
    packet.featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::make_shared<CountingFeature>(counters)});
    packet.featureCommands.push_back(SetRenderFeatureEnabled{{1, 1}, false});
    EXPECT_TRUE(registry.Validate(packet));
    EXPECT_TRUE(registry.Snapshot().empty());
    packet.featureCommands.pop_back();
    EXPECT_FALSE(registry.Validate(packet));
    registry.Apply(packet);
    registry.Shutdown();
    EXPECT_EQ(registry.CollectRetired().size(), 1u);
}

TEST(ViewportMappingTest, AllTransformsUseTheSameCornersForClipAndUiCoordinates)
{
    const std::array<Vector2, 8> expected{
        {{0.2f, 0.3f}, {0.7f, 0.2f}, {0.8f, 0.7f}, {0.3f, 0.8f}, {0.8f, 0.3f}, {0.7f, 0.8f}, {0.2f, 0.7f}, {0.3f, 0.2f}}};
    for (uint32_t i = 0; i < expected.size(); ++i) {
        const ViewportMapping mapping{{80, 40}, static_cast<SurfaceTransform>(i)};
        const auto            point = mapping.ToImage({0.2f, 0.3f});
        const auto            clip  = mapping.ClipTransform() * Vector4{-0.6f, -0.4f, 0.2f, 1};
        EXPECT_NEAR(point.x, expected[i].x, 1e-6f);
        EXPECT_NEAR(point.y, expected[i].y, 1e-6f);
        EXPECT_NEAR(clip.x, point.x * 2 - 1, 1e-6f);
        EXPECT_NEAR(clip.y, point.y * 2 - 1, 1e-6f);
        EXPECT_FLOAT_EQ(clip.z, 0.2f);
        EXPECT_EQ(mapping.LogicalExtent().width, i % 2 ? 40u : 80u);
        EXPECT_EQ(mapping.LogicalExtent().height, i % 2 ? 80u : 40u);
    }
}

TEST(VertexInputResolution, ReordersBySemanticAndRejectsMissingDuplicateOrWrongNumericType)
{
    std::vector<RasterVertexAttribute> attributes{{0, 0, 0, Format::F_RGB32, "POSITION", 0},
                                                  {1, 0, 12, Format::F_RGB32, "NORMAL", 0},
                                                  {2, 0, 24, Format::U_RGBA8, "JOINTS", 0},
                                                  {3, 0, 28, Format::F_RGBA32, "WEIGHTS", 0}};
    ShaderReflection                   reflection;
    reflection.vertexInputs = {
        {"POSITION", 0, 0, ShaderScalarType::FLOAT, 3}, {"JOINTS", 0, 1, ShaderScalarType::UINT, 4}, {"WEIGHTS", 0, 2, ShaderScalarType::FLOAT, 4}};
    const auto resolved = ResolveVertexInputs(attributes, reflection);
    ASSERT_TRUE(std::holds_alternative<std::vector<RasterVertexAttribute>>(resolved));
    const auto &inputs = std::get<std::vector<RasterVertexAttribute>>(resolved);
    ASSERT_EQ(inputs.size(), 3u);
    EXPECT_EQ(inputs[1].location, 1u);
    EXPECT_EQ(inputs[1].offset, 24u);
    EXPECT_EQ(inputs[1].format, Format::U_RGBA8);
    attributes[2].format = Format::F_RGBA32;
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveVertexInputs(attributes, reflection)));
    attributes[2].format = Format::U_RGBA8;
    attributes.push_back(attributes[2]);
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveVertexInputs(attributes, reflection)));
    attributes.pop_back();
    attributes.pop_back();
    EXPECT_TRUE(std::holds_alternative<FrameError>(ResolveVertexInputs(attributes, reflection)));
}

TEST(MaterialVariantSelection, SelectsExactPipelineAndVertexVariant)
{
    const RenderResourceKey               key{Uuid::CreateWithSeed(9901), 1, 1, 1};
    std::array<PreparedMaterialLayout, 3> layouts;
    layouts[0].resource = key;
    layouts[1].resource = key;
    layouts[1].pipeline.entries.push_back({Name("SHADOWS"), 1});
    layouts[2].resource = key;
    layouts[2].skinned  = true;

    ShaderVariant shadow;
    shadow.entries.push_back({Name("SHADOWS"), 1});
    ShaderVariant environment;
    environment.entries.push_back({Name("IBL"), 1});

    EXPECT_EQ(FindMaterialVariant(layouts, key, false, {}), &layouts[0]);
    EXPECT_EQ(FindMaterialVariant(layouts, key, false, shadow), &layouts[1]);
    EXPECT_EQ(FindMaterialVariant(layouts, key, true, {}), &layouts[2]);
    EXPECT_EQ(FindMaterialVariant(layouts, key, false, environment), nullptr);
    EXPECT_EQ(FindMaterialVariant(layouts, key, true, shadow), nullptr);

    PreparedMaterialLayout legacy;
    legacy.resource         = {Uuid::CreateWithSeed(9902), 1, 1, 1};
    legacy.pipelineAgnostic = true;
    const std::array<PreparedMaterialLayout, 1> legacyLayouts{legacy};
    EXPECT_EQ(FindMaterialVariant(legacyLayouts, legacy.resource, false, environment), &legacyLayouts[0]);

    // Old and new material revisions coexist by exact resource identity; a
    // frozen draw never picks the other generation's program.
    std::array<PreparedMaterialLayout, 2> generations;
    generations[0].resource = {Uuid::CreateWithSeed(9903), 1, 1, 1};
    generations[1].resource = {Uuid::CreateWithSeed(9903), 2, 1, 1};
    EXPECT_EQ(FindMaterialVariant(generations, generations[0].resource, false, {}), &generations[0]);
    EXPECT_EQ(FindMaterialVariant(generations, generations[1].resource, false, {}), &generations[1]);
    EXPECT_EQ(FindMaterialVariant(generations, {Uuid::CreateWithSeed(9903), 3, 1, 1}, false, {}), nullptr);
}
