//
// Created on 2026/12/02.
//

#include "CityJson.h"
#include "CitySources.h"
#include <algorithm>
#include <content/scene/SceneLayer.h>
#include <content/scene/SceneStage.h>
#include <filesystem>
#include <framework/application/ModuleManager.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <limits>
#include <pcg/city/builder/CityBuilder.h>

#if defined(SKY_PCG_STATIC_METADATA)
extern "C" sky::IModule *sky_module_create_PCG_City_Metadata();
extern "C" sky::IModule *sky_module_create_Content_Metadata();
#endif

TEST(CityBuilderTest, MetadataSurvivesManagerRestartWithOneDefinition)
{
    const sky::TypeNode *previous     = nullptr;
    const sky::TypeNode *previousPath = nullptr;
    for (int attempt = 0; attempt < 2; ++attempt) {
        sky::ModuleManager manager;
#if defined(SKY_PCG_STATIC_METADATA)
        ASSERT_TRUE(
            manager.AddStaticModule("PCG.City.Metadata", [] { return std::unique_ptr<sky::IModule>(sky_module_create_PCG_City_Metadata()); }));
        ASSERT_TRUE(manager.AddStaticModule("Content.Metadata", [] { return std::unique_ptr<sky::IModule>(sky_module_create_Content_Metadata()); }));
#endif
        ASSERT_TRUE(manager.RegisterModule({"Content.Metadata", {}}));
        ASSERT_TRUE(manager.RegisterModule({"PCG.City.Metadata", {}}));
        ASSERT_TRUE(manager.TopoSort());
        ASSERT_TRUE(manager.LoadModules({}));
        const auto *node = sky::SerializationContext::Get()->FindType("PCG.City.V2.RecipeSource");
        ASSERT_NE(node, nullptr);
        if (previous)
            EXPECT_EQ(previous, node);
        previous             = node;
        const auto *pathNode = sky::SerializationContext::Get()->FindType("Content.SpatialPathSource");
        ASSERT_NE(pathNode, nullptr);
        if (previousPath)
            EXPECT_EQ(previousPath, pathNode);
        previousPath = pathNode;
        EXPECT_TRUE(manager.UnLoadModules());
        EXPECT_FALSE(manager.IsModuleInitialized("PCG.City.Metadata"));
    }
}

TEST(CityBuilderTest, CanonicalJsonSortsKeysDeterministically)
{
    rapidjson::Document doc;
    ASSERT_TRUE(sky::pcg::city::json::Parse("{\"z\":1.0,\"a\":[1,2,\"city\"]}", doc));
    std::string encoded;
    ASSERT_TRUE(sky::pcg::city::json::Encode(doc, encoded, true));
    EXPECT_EQ(encoded, "{\"a\":[1,2,\"city\"],\"z\":1.0}");
}
TEST(CityBuilderTest, CancellationBeforeInputsDoesNotChangeReport)
{
    std::atomic_bool                 cancel = true;
    sky::pcg::city::CityBuildRequest request;
    request.cancelled = &cancel;
    sky::pcg::city::CityBuildReport report;
    report.triangles  = 17;
    const auto status = sky::pcg::city::BuildCity(request, report);
    EXPECT_FALSE(static_cast<bool>(status));
    EXPECT_EQ(status.stage, "cancelled");
    EXPECT_EQ(report.triangles, 17u);
}

TEST(CityBuilderTest, SourceIdentitiesRequireExactUuidText)
{
    using sky::pcg::city::UuidText;
    EXPECT_TRUE(UuidText("57700ded-127d-4350-89e8-f3dac4bc67b0"));
    EXPECT_FALSE(UuidText("57700ded_127d-4350-89e8-f3dac4bc67b0"));
    EXPECT_FALSE(UuidText("00000000-0000-0000-0000-000000000000"));
    const std::string value("57700ded-127d-4350-89e8-f3dac4bc67b0\0suffix", 43);
    EXPECT_FALSE(UuidText(value));
}

namespace {
    using namespace sky::pcg::city;
    class CityBudgetTest : public testing::Test {
    protected:
        void SetUp() override
        {
            docs.nameSpace    = sky::Uuid::CreateFromString("57700ded-127d-4350-89e8-f3dac4bc67b0");
            docs.worldFile    = "city.world";
            docs.sourcePrefix = "generated/";
            docs.manifest.SetArray();
            docs.materials.SetArray();
            ASSERT_TRUE(json::Parse(R"({
                "transform":{"data":{"elements":{"data":{"elements":{
                    "translation":[0,0,0],"rotation":[0,0,0,1],"scale":[1,1,1]}}}}},
                "mesh":{"data":{"elements":{"mesh":"","material":""}}},
                "body":{"data":{"elements":{"kind":0,"gravityEnabled":false,"shape":{}}}},
                "convexShape":{"elements":{"type":1,"points":[],"children":[]}},
                "compoundShape":{"elements":{"type":2,"points":[],"children":[]}},
                "subSystems":[],"sceneActors":[]})",
                                    docs.worldTemplate));
            ASSERT_TRUE(json::Parse(R"({"materials":{"paving":{"color":[0.5,0.5,0.5],"roughness":1,"metallic":0}}})", docs.appearance));
            docs.modules["shared"] = {sky::Uuid::CreateNameV5(docs.nameSpace, "shared").ToString(), "modules/shared.glb", 5, 100};
            assembly.placements    = {{"building/b", "building", "shared", {}, 0}, {"building/a", "building", "shared", {}, 0}};
            limits.max_triangles   = 10;
            limits.max_glb_bytes   = 100;
            report.planningDigest  = "preserved-plan";
        }
        sky::ProductStatus Encode()
        {
            return EncodeLayoutSources(limits, assembly, docs, files, report);
        }
        void ExpectUnchanged(const std::vector<sky::SourceGroupFile> &previousFiles, const CityBuildReport &previous) const
        {
            ASSERT_EQ(files.size(), previousFiles.size());
            for (size_t i = 0; i < files.size(); ++i) {
                EXPECT_EQ(files[i].name, previousFiles[i].name);
                EXPECT_EQ(files[i].bytes, previousFiles[i].bytes);
            }
            EXPECT_EQ(report.cells, previous.cells);
            EXPECT_EQ(report.actors, previous.actors);
            EXPECT_EQ(report.triangles, previous.triangles);
            EXPECT_EQ(report.sourceGlbBytes, previous.sourceGlbBytes);
            EXPECT_EQ(report.planningDigest, previous.planningDigest);
            EXPECT_EQ(report.geometryDigest, previous.geometryDigest);
            EXPECT_EQ(report.planMilliseconds, previous.planMilliseconds);
            EXPECT_EQ(report.geometryMilliseconds, previous.geometryMilliseconds);
            EXPECT_EQ(report.sourceMilliseconds, previous.sourceMilliseconds);
        }
        CityInputs                        limits;
        v2::Assembly                      assembly;
        SourceDocuments                   docs;
        std::vector<sky::SourceGroupFile> files;
        CityBuildReport                   report;
    };
} // namespace

TEST_F(CityBudgetTest, SharedModulesCountExpandedTrianglesAndKeepInclusiveLimits)
{
    const auto accepted = Encode();
    ASSERT_TRUE(static_cast<bool>(accepted)) << accepted.message;
    EXPECT_EQ(report.triangles, 10u);
    EXPECT_EQ(report.sourceGlbBytes, 100u);
    EXPECT_EQ(report.actors, 2u);
    const auto previousFiles  = files;
    const auto previousReport = report;
    limits.max_triangles      = 9;
    const auto rejected       = Encode();
    EXPECT_EQ(rejected.error, sky::ProductError::InvalidData);
    EXPECT_EQ(rejected.state, sky::AssetCommitState::NotCommitted);
    EXPECT_NE(rejected.message.find("dimension=triangles measured=10 limit=9"), std::string::npos);
    EXPECT_NE(rejected.message.find("generatedSurfaceTriangles=0 uniqueSourceGlbBytes=100"), std::string::npos);
    EXPECT_NE(rejected.message.find("module=shared amount=10 placements=2 sample=building/a"), std::string::npos);
    ExpectUnchanged(previousFiles, previousReport);
    std::reverse(assembly.placements.begin(), assembly.placements.end());
    EXPECT_EQ(Encode().message, rejected.message);
    ExpectUnchanged(previousFiles, previousReport);
}

TEST_F(CityBudgetTest, UniqueSourceBytesStayDeduplicatedAcrossModuleAliases)
{
    docs.modules["alias"]         = docs.modules.at("shared");
    assembly.placements[1].module = "alias";
    const auto accepted           = Encode();
    ASSERT_TRUE(static_cast<bool>(accepted)) << accepted.message;
    EXPECT_EQ(report.triangles, 10u);
    EXPECT_EQ(report.sourceGlbBytes, 100u);
    const auto previousFiles  = files;
    const auto previousReport = report;
    limits.max_glb_bytes      = 99;
    const auto rejected       = Encode();
    EXPECT_NE(rejected.message.find("dimension=sourceGlbBytes measured=100 limit=99"), std::string::npos);
    EXPECT_NE(rejected.message.find("module=alias source=modules/shared.glb amount=100 placements=2 sample=building/a"), std::string::npos);
    std::reverse(assembly.placements.begin(), assembly.placements.end());
    EXPECT_EQ(Encode().message, rejected.message);
    ExpectUnchanged(previousFiles, previousReport);
}

TEST_F(CityBudgetTest, ContributorRankingIsBoundedAndStable)
{
    assembly.placements.clear();
    for (uint32_t i = 0; i < 6; ++i) {
        const auto name    = "module-" + std::to_string(i);
        docs.modules[name] = {sky::Uuid::CreateNameV5(docs.nameSpace, name).ToString(), name + ".glb", i + 1u, 1};
        assembly.placements.push_back({"building/" + name, "building", name, {}, 0});
    }
    assembly.geometry.triangles = 3;
    const auto rejected         = Encode();
    EXPECT_NE(rejected.message.find("dimension=triangles measured=24 limit=10"), std::string::npos);
    EXPECT_NE(rejected.message.find("generatedSurfaceTriangles=3"), std::string::npos);
    EXPECT_NE(rejected.message.find("module=module-5 amount=6"), std::string::npos);
    EXPECT_NE(rejected.message.find("module=module-2 amount=3"), std::string::npos);
    EXPECT_EQ(rejected.message.find("module=module-1"), std::string::npos);
    EXPECT_NE(rejected.message.find("omitted=2"), std::string::npos);
    EXPECT_LT(rejected.message.size(), 1536u);
    std::reverse(assembly.placements.begin(), assembly.placements.end());
    EXPECT_EQ(Encode().message, rejected.message);
}

TEST_F(CityBudgetTest, GeneratedSurfaceBytesParticipateWithoutChangingEarlierOutputOnFailure)
{
    limits.max_triangles                               = 11;
    limits.max_glb_bytes                               = 10000;
    assembly.geometry.triangles                        = 1;
    assembly.geometry.cells[{0, 0}]["paving"].vertices = {{0, 0, 0, 0, 1, 0, 0, 0}, {1, 0, 0, 0, 1, 0, 1, 0}, {0, 0, 1, 0, 1, 0, 0, 1}};
    ASSERT_TRUE(json::Parse(R"([{"file":"paving.mat","id":"57700ded-127d-4350-89e8-f3dac4bc67b0"}])", docs.materials));
    const auto accepted = Encode();
    ASSERT_TRUE(static_cast<bool>(accepted)) << accepted.message;
    ASSERT_GT(report.sourceGlbBytes, 100u);
    const auto previousFiles  = files;
    const auto previousReport = report;
    const auto total          = report.sourceGlbBytes;
    limits.max_glb_bytes      = total - 1;
    const auto rejected       = Encode();
    EXPECT_NE(rejected.message.find("dimension=sourceGlbBytes measured=" + std::to_string(total) + " limit=" + std::to_string(total - 1)),
              std::string::npos);
    EXPECT_NE(rejected.message.find("generatedSurfaceBytes=" + std::to_string(total - 100)), std::string::npos);
    EXPECT_NE(rejected.message.find("surface=city-v2-surface-0-0.glb amount=" + std::to_string(total - 100)), std::string::npos);
    EXPECT_NE(rejected.message.find("module=shared source=modules/shared.glb amount=100"), std::string::npos);
    ExpectUnchanged(previousFiles, previousReport);
}

TEST_F(CityBudgetTest, BudgetAccumulatorOverflowRejectsWithoutWrappingOrPublishing)
{
    const auto maximum               = std::numeric_limits<uint64_t>::max();
    limits.max_triangles             = maximum;
    limits.max_glb_bytes             = maximum;
    docs.modules["shared"].triangles = maximum;
    files.push_back({"previous.bin", {1, 2, 3}});
    report.triangles          = 17;
    const auto previousFiles  = files;
    const auto previousReport = report;
    const auto triangles      = Encode();
    EXPECT_NE(triangles.message.find("dimension=triangles measured=overflow limit=" + std::to_string(maximum)), std::string::npos);
    EXPECT_NE(triangles.message.find("module=shared amount=overflow placements=2"), std::string::npos);
    ExpectUnchanged(previousFiles, previousReport);
    docs.modules["shared"].triangles = 0;
    docs.modules["shared"].bytes     = maximum;
    docs.modules["extra"]            = {sky::Uuid::CreateNameV5(docs.nameSpace, "extra").ToString(), "modules/extra.glb", 0, 1};
    assembly.placements[1].module    = "extra";
    const auto bytes                 = Encode();
    EXPECT_NE(bytes.message.find("dimension=sourceGlbBytes measured=overflow limit=" + std::to_string(maximum)), std::string::npos);
    ExpectUnchanged(previousFiles, previousReport);
}

TEST_F(CityBudgetTest, PlacementAndCollisionLimitsReportTheirContributors)
{
    docs.modules["shared"].triangles = 0;
    limits.max_placements            = 512;
    limits.max_collision_pieces      = 2048;
    for (uint32_t i = 2; i < 513; ++i)
        assembly.placements.push_back({"building/" + std::to_string(i), "building", "shared", {}, 0});
    const auto placements = Encode();
    EXPECT_NE(placements.message.find("dimension=placements measured=513 limit=512"), std::string::npos);
    EXPECT_NE(placements.message.find("module=shared amount=513 placements=513"), std::string::npos);
    assembly.placements.clear();
    for (uint32_t i = 0; i < 2049; ++i)
        assembly.collisions.push_back({"body/" + std::to_string(i), {}});
    const auto collisions = Encode();
    EXPECT_NE(collisions.message.find("dimension=collisionPieces measured=2049 limit=2048"), std::string::npos);
    EXPECT_NE(collisions.message.find("collision=body/0 amount=1"), std::string::npos);
    EXPECT_NE(collisions.message.find("omitted=2045"), std::string::npos);
    assembly.collisions.resize(1);
    assembly.collisions.front().points.resize(65);
    const auto vertices = Encode();
    EXPECT_NE(vertices.message.find("dimension=convexVertices measured=65 limit=64"), std::string::npos);
    EXPECT_NE(vertices.message.find("collision=body/0 amount=65"), std::string::npos);
}

TEST_F(CityBudgetTest, ActorBudgetIncludesTemplateActorsAndPreservesAcceptedOutput)
{
    limits.max_actors      = 768;
    auto      &allocator   = docs.worldTemplate.GetAllocator();
    auto      &actors      = docs.worldTemplate["sceneActors"];
    const auto appendActor = [&](uint32_t index) {
        const auto id = sky::Uuid::CreateNameV5(docs.nameSpace, "template/" + std::to_string(index)).ToString();
        actors.PushBack(json::Object({{"uuid", json::Text(id, allocator)}}, allocator), allocator);
    };
    for (uint32_t i = 0; i < 766; ++i)
        appendActor(i);
    const auto accepted = Encode();
    ASSERT_TRUE(static_cast<bool>(accepted)) << accepted.message;
    EXPECT_EQ(report.actors, 768u);
    const auto previousFiles  = files;
    const auto previousReport = report;
    appendActor(766);
    const auto rejected = Encode();
    EXPECT_NE(rejected.message.find("dimension=actors measured=769 limit=768"), std::string::npos);
    EXPECT_NE(rejected.message.find("generatedSurfaceActors=0 collisionActors=0 templateActors=767"), std::string::npos);
    EXPECT_NE(rejected.message.find("module=shared amount=2 placements=2"), std::string::npos);
    ExpectUnchanged(previousFiles, previousReport);
}

TEST_F(CityBudgetTest, DuplicatePlacementActorIdentityWithSceneActorIsRejected)
{
    auto       &allocator = docs.worldTemplate.GetAllocator();
    const auto  duplicate = sky::Uuid::CreateNameV5(docs.nameSpace, assembly.placements.front().id).ToString();
    docs.worldTemplate["sceneActors"].PushBack(json::Object({{"uuid", json::Text(duplicate, allocator)}}, allocator), allocator);
    const auto previousFiles  = files;
    const auto previousReport = report;
    const auto rejected       = Encode();
    EXPECT_EQ(rejected.error, sky::ProductError::InvalidData);
    EXPECT_NE(rejected.message.find("duplicate or invalid v2 World actor identity"), std::string::npos);
    ExpectUnchanged(previousFiles, previousReport);
}

TEST_F(CityBudgetTest, StreamingModeEmitsCellsInstancedBatchesAndHlodClusters)
{
    limits.max_triangles                 = 0;
    limits.max_glb_bytes                 = 0;
    limits.streaming.enabled             = true;
    limits.streaming.cellSize            = 128.0;
    limits.streaming.loadRadius          = 256.0;
    limits.streaming.unloadRadius        = 320.0;
    limits.streaming.useInstancing       = true;
    limits.streaming.generateHlod        = true;
    limits.streaming.hlodClusterSize     = 256.0;
    limits.streaming.hlodLoadRadius      = 1200.0;
    limits.streaming.hlodUnloadRadius    = 1500.0;
    limits.streaming.hlodTargetRatio     = 0.25;

    ASSERT_TRUE(json::Parse(R"([{"file":"paving.mat","id":"57700ded-127d-4350-89e8-f3dac4bc67b0"}])", docs.materials));
    assembly.geometry.cellSize = 128.0;
    for (int32_t cx = 0; cx < 2; ++cx) {
        const CellKey key{cx, 0};
        assembly.geometry.cellOrigins[key] = {(cx + 0.5) * 128.0, 0.0, 64.0};
        auto &verts                        = assembly.geometry.cells[key]["paving"].vertices;
        for (int i = 0; i < 6; ++i) {
            const double x0 = static_cast<double>(i) * 10.0;
            verts.push_back({x0, 0, 0, 0, 1, 0, 0, 0});
            verts.push_back({x0 + 10.0, 0, 0, 0, 1, 0, 1, 0});
            verts.push_back({x0, 0, 10.0, 0, 1, 0, 0, 1});
            assembly.geometry.triangles += 1;
        }
    }
    assembly.placements.clear();
    for (int i = 0; i < 12; ++i) {
        const double x = (i < 6) ? (20.0 + i * 5.0) : (150.0 + (i - 6) * 5.0);
        assembly.placements.push_back({"lamp/" + std::to_string(i), "block", "shared", {x, 0.0, 30.0}, 0.5});
    }

    const auto status = Encode();
    ASSERT_TRUE(static_cast<bool>(status)) << status.message;
    EXPECT_EQ(report.cells, 2u);
    EXPECT_EQ(report.hlodClusters, 1u);
    EXPECT_EQ(report.instancedBatches, 2u);

    const auto worldIt = std::find_if(files.begin(), files.end(), [](const auto &f) { return f.name == "city.world"; });
    ASSERT_NE(worldIt, files.end());
    rapidjson::Document worldDoc;
    ASSERT_TRUE(json::Parse({reinterpret_cast<const char *>(worldIt->bytes.data()), worldIt->bytes.size()}, worldDoc));
    ASSERT_TRUE(worldDoc.HasMember("cells") && worldDoc["cells"].IsArray());
    // 1 HLOD cluster cell + 2 detail cells = 3 streaming cells.
    ASSERT_EQ(worldDoc["cells"].Size(), 3u);
    size_t hlodLinkedCount = 0;
    for (const auto &cell : worldDoc["cells"].GetArray()) {
        ASSERT_TRUE(cell.HasMember("bounds") && cell.HasMember("loadRadius") && cell.HasMember("unloadRadius"));
        if (cell.HasMember("hlodCell"))
            ++hlodLinkedCount;
    }
    EXPECT_EQ(hlodLinkedCount, 2u);
    const auto hlodGlb = std::find_if(files.begin(), files.end(), [](const auto &f) { return f.name == "city-v2-hlod-0-0.glb"; });
    EXPECT_NE(hlodGlb, files.end());
}

TEST_F(CityBudgetTest, LayeredStreamingModeEmitsNativeAssemblyAndPayloadCells)
{
    limits.max_triangles              = 0;
    limits.max_glb_bytes              = 0;
    limits.streaming.enabled          = true;
    limits.streaming.emitLayeredWorld = true;
    limits.streaming.cellSize         = 128.0;
    limits.streaming.loadRadius       = 256.0;
    limits.streaming.unloadRadius     = 320.0;
    limits.streaming.useInstancing    = true;
    limits.streaming.generateHlod     = true;
    limits.streaming.hlodClusterSize  = 256.0;
    limits.streaming.hlodLoadRadius   = 1200.0;
    limits.streaming.hlodUnloadRadius = 1500.0;

    ASSERT_TRUE(json::Parse(R"([{"file":"paving.mat","id":"57700ded-127d-4350-89e8-f3dac4bc67b0"}])", docs.materials));
    assembly.geometry.cellSize = 128.0;
    const CellKey key{0, 0};
    assembly.geometry.cellOrigins[key] = {64.0, 0.0, 64.0};
    auto &verts                        = assembly.geometry.cells[key]["paving"].vertices;
    for (int i = 0; i < 4; ++i) {
        const double x0 = static_cast<double>(i) * 10.0;
        verts.push_back({x0, 0, 0, 0, 1, 0, 0, 0});
        verts.push_back({x0 + 10.0, 0, 0, 0, 1, 0, 1, 0});
        verts.push_back({x0, 0, 10.0, 0, 1, 0, 0, 1});
        assembly.geometry.triangles += 1;
    }

    const auto status = Encode();
    ASSERT_TRUE(static_cast<bool>(status)) << status.message;

    // Write generated layered files into a temp directory and open lazily with SceneStage.
    const auto tempDir = std::filesystem::temp_directory_path() / ("sky-city-layered-" + sky::Uuid::Create().ToString());
    std::filesystem::create_directories(tempDir);
    for (const auto &f : files) {
        if (f.name.ends_with(".world")) {
            std::ofstream os(tempDir / f.name, std::ios::binary);
            os.write(reinterpret_cast<const char *>(f.bytes.data()), static_cast<std::streamsize>(f.bytes.size()));
        }
    }

    std::unique_ptr<sky::scene::SceneStage> stage;
    const auto openStatus = sky::scene::SceneStage::Open((tempDir / "city.world").string(), stage, sky::scene::SceneLoadPolicy::LOAD_NONE);
    ASSERT_TRUE(static_cast<bool>(openStatus)) << openStatus.message;
    const auto payloadPaths = stage->CollectPayloadPrimPaths();
    EXPECT_EQ(payloadPaths.size(), 2u); // 1 HLOD cell + 1 detail cell
    for (const auto &pp : payloadPaths) {
        EXPECT_FALSE(stage->IsPayloadLoaded(pp));
        sky::scene::ComposedPrim prim;
        ASSERT_TRUE(static_cast<bool>(stage->ReadPrim(pp, prim)));
        EXPECT_TRUE(prim.streamingCell.has_value());
        EXPECT_TRUE(prim.streamingCell->hasBounds);
        ASSERT_TRUE(static_cast<bool>(stage->LoadPayload(pp)));
        EXPECT_TRUE(stage->IsPayloadLoaded(pp));
    }

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}
