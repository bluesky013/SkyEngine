#include <animation/assets/AnimationComponentData.h>
#include <animation/assets/ClipAssetReflection.h>
#include <animation/assets/GraphAsset.h>
#include <animation/assets/SkeletonAssetReflection.h>
#include <animation/builder/ClipBuilder.h>
#include <animation/builder/GraphBuilder.h>
#include <animation/builder/SkeletonBuilder.h>
#include <animation/editor/AnimationMcpProvider.h>
#include <animation/world/AnimationClipSource.h>
#include <animation/world/AnimationComponent.h>
#include <animation/world/AnimationSkeletonSource.h>
#include <animation/world/AnimationWorldHost.h>
#include <animation/world/SocketAttachmentComponent.h>

#include <core/file/FileSystem.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/document/EditorWorldContext.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/Interface.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <mcp/McpRegistry.h>
#include <rapidjson/document.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

using namespace sky;
using namespace sky::animation;
using namespace sky::animation::editor;
using namespace sky::editor;
using namespace sky::mcp;

namespace {

    bool ParseJson(const std::string &text, rapidjson::Document &doc)
    {
        doc.Parse(text.c_str(), text.size());
        return !doc.HasParseError() && doc.IsObject();
    }

    McpToolResult CallToolSync(std::string_view toolName, std::string argsJson = "{}")
    {
        McpToolDesc    desc;
        McpToolHandler handler;
        auto          *reg = McpRegistry::Get();
        if (reg == nullptr || !reg->FindTool(toolName, desc, handler)) {
            return McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "tool not found"));
        }
        McpToolResult result;
        bool          called = false;
        handler(McpToolInvocation{1, std::string(toolName), std::move(argsJson), McpPermissionTier::ASSET_AND_CONSOLE},
                [&](McpToolResult r) {
                    result = std::move(r);
                    called = true;
                });
        if (!called) {
            return McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "tool did not invoke continuation"));
        }
        return result;
    }

    McpResourceResult ReadResourceSync(std::string_view uri)
    {
        auto *reg = McpRegistry::Get();
        if (reg == nullptr) {
            return McpResourceResult::FromError(std::string(uri), McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "registry missing"));
        }
        McpResourceDesc                              desc;
        McpResourceHandler                           handler;
        std::unordered_map<std::string, std::string> params;
        if (!reg->ResolveResource(uri, desc, handler, params)) {
            return McpResourceResult::FromError(std::string(uri), McpStatus::Error(McpErrorCode::NOT_FOUND, "resource not found"));
        }
        return handler(McpResourceReadRequest{1, std::string(uri), std::move(params), McpPermissionTier::READ_ONLY});
    }

    class AnimationMcpTestEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override
        {
            auto *ctx = SerializationContext::Get();
            RegisterClipAssetTypes(ctx);
            RegisterGraphAssets(ctx);
            RegisterSkeletonAssetTypes(ctx);
            AnimationComponent::Reflect(ctx);
            SocketAttachmentComponent::Reflect(ctx);

            auto *bm = AssetBuilderManager::Get();
            bm->RegisterBuilder(new SkeletonBuilder());
            bm->RegisterBuilder(new ClipBuilder());
            bm->RegisterBuilder(new GraphBuilder());
        }
    };

    class AnimationMcpFixture : public ::testing::Test {
    protected:
        void SetUp() override
        {
            std::error_code ec;
            root = std::filesystem::temp_directory_path(ec) / ("sky-anim-mcp-" + Uuid::Create().ToString());
            ASSERT_FALSE(ec);
            std::filesystem::create_directories(root / "assets", ec);
            std::filesystem::create_directories(root / "products", ec);
            ASSERT_FALSE(ec);

            sourceFs  = new NativeFileSystem(FilePath(root / "assets"));
            productFs = new NativeFileSystem(FilePath(root / "products"));
            AssetDataBase::Get()->SetWorkSpaceFs(sourceFs);
            AssetManager::Get()->SetSourceCatalog(AssetDataBase::Get());
            bundleName = "mcp-test-" + Uuid::Create().ToString();
            AssetManager::Get()->AddAssetProductBundle(new HashedAssetBundle(productFs, bundleName));
            EditorAssetCatalog::Get()->Refresh();

            clipSource     = CreateAnimationClipSource();
            skeletonSource = CreateAnimationSkeletonSource();
            worldHost      = CreateAnimationWorldHost();
            Interface<IAnimationClipSource>::Get()->Register(*clipSource);
            Interface<IAnimationSkeletonSource>::Get()->Register(*skeletonSource);
            Interface<IAnimationInstanceControl>::Get()->Register(*worldHost);
            Interface<IAnimationPoseQuery>::Get()->Register(*worldHost);

            world = WorldPtr(World::CreateWorld());
            world->AddSubSystem(Name(ANIMATION_WORLD_SYSTEM), worldHost->CreateSystem().release());
            EditorWorldContext::Get()->SetWorld(world.Get(), true);

            provider = std::make_unique<AnimationMcpProvider>();
            ASSERT_TRUE(provider->Register(*McpRegistry::Get()));
        }

        void TearDown() override
        {
            if (provider) {
                provider->Unregister(*McpRegistry::Get());
                provider.reset();
            }
            EditorWorldContext::Get()->SetWorld(nullptr, false);
            world.Reset(nullptr);
            EditorCore::GetCommandService().Clear();

            Interface<IAnimationPoseQuery>::Get()->UnRegister();
            Interface<IAnimationInstanceControl>::Get()->UnRegister();
            Interface<IAnimationSkeletonSource>::Get()->UnRegister();
            Interface<IAnimationClipSource>::Get()->UnRegister();
            worldHost.reset();
            skeletonSource.reset();
            clipSource.reset();

            AssetExecutor::Get()->WaitForAll();
            AssetDataBase::Get()->Reset();
            AssetManager::Get()->SetSourceCatalog(nullptr);
            EditorAssetCatalog::Get()->Refresh();
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }

        void CookSourceNow(const std::string &uuidStr, const std::string &ext)
        {
            const auto info = AssetDataBase::Get()->FindAsset(Uuid::CreateFromString(uuidStr));
            ASSERT_NE(info, nullptr) << uuidStr;
            auto *builder = AssetBuilderManager::Get()->QueryBuilder(ext);
            ASSERT_NE(builder, nullptr) << ext;
            AssetBuildRequest req;
            req.file      = AssetDataBase::Get()->OpenFile(info->path);
            req.assetInfo = info;
            req.bundle = req.target = bundleName;
            AssetBuildResult res{};
            builder->Request(req, res);
            ASSERT_EQ(res.retCode, AssetBuildRetCode::SUCCESS) << res.error;
            AssetExecutor::Get()->WaitForAll();
        }

        std::filesystem::path                     root;
        NativeFileSystemPtr                       sourceFs;
        NativeFileSystemPtr                       productFs;
        std::string                               bundleName;
        std::unique_ptr<IAnimationClipSource>     clipSource;
        std::unique_ptr<IAnimationSkeletonSource> skeletonSource;
        std::unique_ptr<AnimationWorldHost>       worldHost;
        WorldPtr                                  world;
        std::unique_ptr<AnimationMcpProvider>     provider;
    };

} // namespace

TEST_F(AnimationMcpFixture, EndToEndSkeletonSkinClipGraphBindingAttachmentAndPreviewWorkflow)
{
    // 1. Read schema resource.
    {
        const auto schemaRes = ReadResourceSync("sky://animation/schema");
        ASSERT_TRUE(schemaRes.status) << schemaRes.status.message;
        rapidjson::Document sDoc;
        ASSERT_TRUE(ParseJson(schemaRes.content, sDoc));
        EXPECT_TRUE(sDoc.HasMember("graphNodeKinds"));
        EXPECT_TRUE(sDoc.HasMember("skinSolverModes"));
        EXPECT_TRUE(sDoc.HasMember("proceduralClipPresets"));
    }

    // 2. Create humanoid skeleton via MCP & verify socket edit preserves layoutSignature.
    std::string skelUuid;
    uint64_t    origLayout = 0;
    {
        const auto res = CallToolSync("animation_skeleton", R"({
            "path": "Project/anim/hero.skeleton",
            "preset": "humanoid",
            "height": 1.8,
            "includeDefaultSockets": true,
            "cook": false
        })");
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        skelUuid   = doc["assetUuid"].GetString();
        origLayout = doc["layoutSignature"].GetUint64();
        EXPECT_GT(doc["boneCount"].GetUint64(), 15u);
        EXPECT_GT(doc["socketCount"].GetUint64(), 0u);
    }

    {
        const std::string args = std::string(R"json({"assetUuid": ")json") + skelUuid +
                                 R"json(", "upsertSockets": [{"name": "back_shield", "bone": "Chest", "translation": [0, 0.1, -0.2]}], "cook": false})json";
        const auto res = CallToolSync("animation_skeleton", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        EXPECT_TRUE(doc["layoutPreserved"].GetBool());
        EXPECT_EQ(doc["layoutSignature"].GetUint64(), origLayout);
    }

    // Read skeleton detail resource.
    {
        const auto skelRes = ReadResourceSync("sky://animation/skeleton/" + skelUuid);
        ASSERT_TRUE(skelRes.status) << skelRes.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(skelRes.content, doc));
        EXPECT_GT(doc["boneCount"].GetUint64(), 15u);
        ASSERT_TRUE(doc.HasMember("source") && doc["source"].HasMember("bones"));
        EXPECT_GT(doc["source"]["bones"].Size(), 15u);
    }

    // 3. Create & edit .skinrig declarative auto-skinning asset.
    std::string skinRigUuid;
    const Uuid  fakeMeshUuid = Uuid::Create();
    {
        const std::string args = std::string(R"json({"path": "Project/anim/hero.skinrig", "sourceMesh": ")json") +
                                 fakeMeshUuid.ToString() + R"json(", "skeleton": ")json" + skelUuid +
                                 R"json(", "solverMode": "geodesic_voxel", "defaultRadius": 0.14, "smoothingIterations": 2, "mirrorX": true, "cook": false})json";
        const auto res = CallToolSync("animation_skin", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        skinRigUuid = doc["assetUuid"].GetString();
        EXPECT_EQ(std::string(doc["solverMode"].GetString()), "geodesic_voxel");
    }
    {
        const std::string args = std::string(R"json({"assetUuid": ")json") + skinRigUuid +
                                 R"json(", "solverMode": "bone_capsule", "smoothingIterations": 4, "upsertPartBindings": [{"part": "helmet", "bone": "Head"}], "cook": false})json";
        const auto res = CallToolSync("animation_skin", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        EXPECT_EQ(std::string(doc["assetUuid"].GetString()), skinRigUuid);
    }

    // 4. Create procedural + IK-baked clips via MCP, inspect them, and edit them.
    std::string idleClipUuid;
    std::string walkClipUuid;
    {
        const std::string args = std::string(R"json({"path": "Project/anim/idle.anim", "skeletonUuid": ")json") + skelUuid +
                                 R"json(", "preset": "idle_breathe", "frameRate": 30, "frameCount": 30, "makeLoopable": true, "cook": false})json";
        const auto res = CallToolSync("animation_clip", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        idleClipUuid = doc["assetUuid"].GetString();
    }
    {
        const std::string args = std::string(R"json({"path": "Project/anim/walk_ik.anim", "skeletonUuid": ")json") + skelUuid +
                                 R"json(", "preset": "walk_cycle", "frameRate": 30, "frameCount": 30, "poseKeys": [{"frame": 15, "ikGoals": [{"rootBone": "RightUpperArm", "midBone": "RightLowerArm", "tipBone": "RightHand", "target": [0.35, 1.3, 0.35]}]}], "events": [{"time": 0.25, "name": "FootstepL"}], "cook": false})json";
        const auto res = CallToolSync("animation_clip", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        walkClipUuid = doc["assetUuid"].GetString();
    }

    // Inspect clip at frame 15.
    {
        const std::string args = std::string(R"json({"assetUuid": ")json") + walkClipUuid +
                                 R"json(", "frames": [0, 15], "bones": ["Hips", "RightHand"]})json";
        const auto res = CallToolSync("animation_clip_inspect", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        ASSERT_EQ(doc["samples"].Size(), 2u);
    }

    // Edit clip: mirror & add event.
    {
        const std::string args = std::string(R"json({"assetUuid": ")json") + walkClipUuid +
                                 R"json(", "op": "make_loopable", "blendFrames": 3, "upsertEvents": [{"time": 0.75, "name": "FootstepR"}], "cook": false})json";
        const auto res = CallToolSync("animation_clip", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        EXPECT_GE(doc["eventCount"].GetUint64(), 2u);
    }

    // Read clip resource.
    {
        const auto cRes = ReadResourceSync("sky://animation/clip/" + walkClipUuid);
        ASSERT_TRUE(cRes.status) << cRes.status.message;
    }

    // 5. Create & edit Graph v3 asset.
    std::string graphUuid;
    {
        const std::string args = std::string(R"json({"path": "Project/anim/hero.graph", "template": "locomotion_sm", "skeletonUuid": ")json") +
                                 skelUuid + R"json(", "idleClipUuid": ")json" + idleClipUuid +
                                 R"json(", "walkClipUuid": ")json" + walkClipUuid + R"json(", "cook": false})json";
        const auto res = CallToolSync("animation_graph", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        graphUuid = doc["assetUuid"].GetString();
        EXPECT_TRUE(doc["executableValid"].GetBool());
    }
    {
        const std::string args = std::string(R"json({"assetUuid": ")json") + graphUuid +
                                 R"json(", "setLocomotionRootBone": "Hips", "cook": false})json";
        const auto res = CallToolSync("animation_graph", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        EXPECT_TRUE(doc["executableValid"].GetBool());
    }
    {
        const auto gRes = ReadResourceSync("sky://animation/graph/" + graphUuid);
        ASSERT_TRUE(gRes.status) << gRes.status.message;
    }

    // Verify catalog listing resource sees all created animation assets.
    {
        const auto assetsRes = ReadResourceSync("sky://animation/assets");
        ASSERT_TRUE(assetsRes.status) << assetsRes.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(assetsRes.content, doc));
        EXPECT_GE(doc["count"].GetUint64(), 5u);
    }

    // Cook skeleton, clips, and graph into the test product bundle so runtime world can bind & preview!
    ASSERT_NO_FATAL_FAILURE(CookSourceNow(skelUuid, ".skeleton"));
    ASSERT_NO_FATAL_FAILURE(CookSourceNow(idleClipUuid, ".anim"));
    ASSERT_NO_FATAL_FAILURE(CookSourceNow(walkClipUuid, ".anim"));
    ASSERT_NO_FATAL_FAILURE(CookSourceNow(graphUuid, ".graph"));

    // 6. Bind Hero actor and attach Weapon actor to `hand_r_weapon` socket (both undoable).
    auto *hero   = world->CreateActor("Hero");
    auto *weapon = world->CreateActor("Sword");

    {
        const std::string args = std::string(R"json({"actorUuid": ")json") + hero->GetUuid().ToString() +
                                 R"json(", "animation": {"mode": "Graph", "skeleton": ")json" + skelUuid +
                                 R"json(", "graph": ")json" + graphUuid + R"json(", "autoplay": true}})json";
        const auto res = CallToolSync("animation_scene_edit", args);
        ASSERT_TRUE(res.status) << res.status.message;
        auto *ac = hero->GetComponent<AnimationComponent>();
        ASSERT_NE(ac, nullptr);
        EXPECT_EQ(ac->GetMode(), AnimationMode::Graph);
        EXPECT_EQ(ac->GetGraphUuid().ToString(), graphUuid);
    }

    // Self-attachment must be rejected cleanly.
    {
        const std::string args = std::string(R"json({"actorUuid": ")json") + weapon->GetUuid().ToString() +
                                 R"json(", "attachment": {"targetActorUuid": ")json" + weapon->GetUuid().ToString() +
                                 R"json(", "targetKind": "Socket", "targetName": "hand_r_weapon"}})json";
        const auto bad = CallToolSync("animation_scene_edit", args);
        EXPECT_FALSE(bad.status);
    }

    {
        const std::string args = std::string(R"json({"actorUuid": ")json") + weapon->GetUuid().ToString() +
                                 R"json(", "attachment": {"targetActorUuid": ")json" + hero->GetUuid().ToString() +
                                 R"json(", "targetKind": "Socket", "targetName": "hand_r_weapon"}})json";
        const auto res = CallToolSync("animation_scene_edit", args);
        ASSERT_TRUE(res.status) << res.status.message;
        auto *sa = weapon->GetComponent<SocketAttachmentComponent>();
        ASSERT_NE(sa, nullptr);
        EXPECT_EQ(sa->GetTargetActor(), hero->GetUuid());
        EXPECT_EQ(sa->GetTargetName(), "hand_r_weapon");
    }

    // Pump world ticks + asset executor so products bind cleanly.
    for (int i = 0; i < 4; ++i) {
        world->Tick(0.f);
        AssetExecutor::Get()->WaitForAll();
    }
    world->StartSimulation();
    world->Tick(0.1f);

    // Non-integer trim bounds must be rejected explicitly.
    {
        const std::string badTrim = std::string(R"json({"assetUuid": ")json") + walkClipUuid +
                                    R"json(", "op": "trim", "startFrame": 0.5, "endFrame": 5, "cook": false})json";
        const auto res = CallToolSync("animation_clip", badTrim);
        EXPECT_FALSE(res.status);
    }

    // 7. Control preview playback, set `Speed=2` (integer->float coercion), and query socket world position!
    {
        const std::string args = std::string(R"json({"actorUuid": ")json") + hero->GetUuid().ToString() +
                                 R"json(", "action": "play", "parameters": {"Speed": 2}, "querySockets": ["hand_r_weapon", "back_shield"]})json";
        const auto res = CallToolSync("animation_preview", args);
        ASSERT_TRUE(res.status) << res.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(res.contentJson, doc));
        EXPECT_TRUE(doc["playing"].GetBool());
        ASSERT_TRUE(doc.HasMember("socketWorldPositions"));
        EXPECT_TRUE(doc["socketWorldPositions"].HasMember("hand_r_weapon"));
        EXPECT_TRUE(doc["socketWorldPositions"].HasMember("back_shield"));
    }

    // Unknown graph parameter in preview must fail explicitly.
    {
        const std::string badParam = std::string(R"json({"actorUuid": ")json") + hero->GetUuid().ToString() +
                                     R"json(", "action": "play", "parameters": {"nonexistent_param": true}})json";
        const auto res = CallToolSync("animation_preview", badParam);
        EXPECT_FALSE(res.status);
    }

    // Read runtime telemetry resource.
    {
        const auto rtRes = ReadResourceSync("sky://animation/runtime/world");
        ASSERT_TRUE(rtRes.status) << rtRes.status.message;
        rapidjson::Document doc;
        ASSERT_TRUE(ParseJson(rtRes.content, doc));
        EXPECT_TRUE(doc["active"].GetBool());
        EXPECT_EQ(doc["activeInstances"].GetUint(), 1u);
        EXPECT_EQ(doc["attachmentCount"].GetUint(), 1u);
    }

    // Undo attachment edit removes SocketAttachmentComponent cleanly.
    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_EQ(weapon->GetComponent<SocketAttachmentComponent>(), nullptr);
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    testing::AddGlobalTestEnvironment(new AnimationMcpTestEnvironment());
    return RUN_ALL_TESTS();
}
