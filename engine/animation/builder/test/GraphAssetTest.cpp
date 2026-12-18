#include <animation/assets/GraphAsset.h>
#include <core/archive/MemoryStreamArchive.h>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::animation;

namespace {

    GraphSource MakeV3Source()
    {
        GraphSource source;
        auto       &graph = source.definition;
        graph.document    = Uuid::Create();
        graph.skeleton    = Uuid::Create();

        GraphNode clip;
        clip.id   = Uuid::Create();
        clip.kind = GraphNodeKind::Clip;
        clip.clip = Uuid::Create();

        GraphNode output;
        output.id   = Uuid::Create();
        output.kind = GraphNodeKind::Output;

        graph.output     = output.id;
        graph.nodes      = {clip, output};
        graph.links      = {{Uuid::Create(), clip.id, GraphPin::Result, output.id, GraphPin::Pose}};
        graph.parameters = {
            {Uuid::Create(), "speed", GraphParameterType::Float, 0.5f},
            {Uuid::Create(), "moving", GraphParameterType::Bool, false},
            {Uuid::Create(), "jump", GraphParameterType::Trigger, false},
            {Uuid::Create(), "aim", GraphParameterType::Vec3, Vector3(1.f, 2.f, 3.f)},
        };
        graph.boneMasks     = {{Uuid::Create(), "UpperBody", {"spine"}, true}};
        source.editor.nodes = {{clip.id, 12.f, 24.f}};
        source.editor.panX  = 17.f;
        return source;
    }

} // namespace

TEST(GraphAssetV3, SourceRoundTripPreservesTypesMasksAndLayout)
{
    const auto  source = MakeV3Source();
    std::string text;
    ASSERT_TRUE(WriteGraphSource(source, text));

    GraphSource decoded;
    ASSERT_TRUE(ParseGraphSource(text, decoded));
    EXPECT_EQ(decoded.definition.version, GRAPH_VERSION);
    EXPECT_EQ(decoded.definition.document, source.definition.document);
    ASSERT_EQ(decoded.definition.parameters.size(), 4u);
    EXPECT_TRUE(std::holds_alternative<float>(decoded.definition.parameters[0].defaultValue));
    EXPECT_TRUE(std::holds_alternative<bool>(decoded.definition.parameters[1].defaultValue));
    EXPECT_TRUE(std::holds_alternative<Vector3>(decoded.definition.parameters[3].defaultValue));
    ASSERT_EQ(decoded.definition.boneMasks.size(), 1u);
    EXPECT_FLOAT_EQ(decoded.editor.panX, 17.f);

    std::string repeated;
    ASSERT_TRUE(WriteGraphSource(decoded, repeated));
    EXPECT_EQ(repeated, text);

    const auto prior = decoded.definition.document;
    EXPECT_FALSE(ParseGraphSource("[]", decoded));
    EXPECT_EQ(decoded.definition.document, prior);
    EXPECT_FALSE(ParseGraphSource("{\"version\":99}", decoded));
}

TEST(GraphAssetV3, LegacyEmptySourceMigratesToV3Draft)
{
    GraphSource source;
    const auto  owner = Uuid::Create();
    ASSERT_TRUE(ParseGraphSource("{\"version\":1}", source, owner));
    EXPECT_EQ(source.definition.document, owner);
    EXPECT_EQ(source.definition.version, GRAPH_VERSION);
    EXPECT_TRUE(ValidateGraphSource(source));
    EXPECT_FALSE(ValidateGraph(source.definition));
}

TEST(GraphAssetV3, ProductRoundTripAndCorruptionRejection)
{
    GraphAssetData data;
    ASSERT_TRUE(CompileGraphDefinition(MakeV3Source().definition, data.graph));

    OMemoryArchive      output;
    BinaryOutputArchive writer(output);
    data.Save(writer);
    ASSERT_TRUE(writer.IsValid());

    IMemoryArchive     input(output.Data(), output.Size());
    BinaryInputArchive reader(input);
    GraphAssetData     decoded;
    decoded.Load(reader);
    ASSERT_TRUE(decoded.IsLoadValid());
    EXPECT_EQ(decoded.graph.dependencies, data.graph.dependencies);
    EXPECT_EQ(decoded.graph.topologicalNodes, data.graph.topologicalNodes);
    EXPECT_EQ(decoded.graph.definition.parameters.size(), 4u);

    // Truncated stream rejected cleanly.
    IMemoryArchive     shortInput(output.Data(), output.Size() - 2);
    BinaryInputArchive shortReader(shortInput);
    decoded.Load(shortReader);
    EXPECT_FALSE(decoded.IsLoadValid());

    // Legacy product binary rejected with recook message.
    const uint32_t     legacy = 1;
    IMemoryArchive     oldInput(reinterpret_cast<const char *>(&legacy), sizeof(legacy));
    BinaryInputArchive oldReader(oldInput);
    decoded.Load(oldReader);
    EXPECT_FALSE(decoded.IsLoadValid());
    ASSERT_FALSE(decoded.validation.diagnostics.empty());
    EXPECT_NE(decoded.validation.diagnostics[0].message.find("recook"), std::string::npos);
}
