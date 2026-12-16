//
// Created on 2026/12/15.
//

#include <gtest/gtest.h>

#include <content/editor/LayeredSceneDocument.h>
#include <content/scene/SceneStage.h>
#include <editor/core/EditorCore.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/log/LogService.h>
#include <editor/core/play/PlaySession.h>
#include <editor/core/profiler/FrameProfilerModel.h>
#include <editor/core/viewport/EditorCamera.h>
#include <editor/core/viewport/ViewportManager.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <mcp/McpRegistry.h>
#include <mcp_editor/McpEditorProvider.h>
#include <rapidjson/document.h>
#include <script/ScriptComponent.h>
#include <script/ScriptWorldSubSystem.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

using namespace sky;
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

        McpToolInvocation inv;
        inv.requestId     = 1;
        inv.toolName      = std::string(toolName);
        inv.argumentsJson = std::move(argsJson);
        inv.activeTier    = McpPermissionTier::SCRIPT_EXEC;

        McpToolResult captured;
        bool          called = false;
        handler(inv, [&](McpToolResult res) {
            captured = std::move(res);
            called   = true;
        });
        if (!called) {
            return McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "sync tool did not complete"));
        }
        return captured;
    }

    McpResourceResult ReadResourceSync(std::string_view uri)
    {
        McpResourceDesc                              desc;
        McpResourceHandler                           handler;
        std::unordered_map<std::string, std::string> params;
        auto                                        *reg = McpRegistry::Get();
        if (reg == nullptr || !reg->ResolveResource(uri, desc, handler, params)) {
            return McpResourceResult::FromError(std::string(uri),
                                                McpStatus::Error(McpErrorCode::NOT_FOUND, "resource not found"));
        }
        McpResourceReadRequest req;
        req.requestId  = 1;
        req.uri        = std::string(uri);
        req.pathParams = std::move(params);
        req.activeTier = McpPermissionTier::SCRIPT_EXEC;
        return handler(req);
    }

    struct ContainerTestCompData {
        std::vector<int32_t>       scores;
        std::optional<std::string> subtitle;
        std::map<std::string, int> weights;
    };

    class ContainerTestComponent final : public ComponentAdaptor<ContainerTestCompData> {
    public:
        COMPONENT_RUNTIME_INFO(ContainerTestComponent)

        static void Reflect(SerializationContext *ctx)
        {
            ctx->Register<ContainerTestCompData>("ContainerTestCompData")
                .Member<&ContainerTestCompData::scores>("scores")
                .Member<&ContainerTestCompData::subtitle>("subtitle")
                .Member<&ContainerTestCompData::weights>("weights");
            ctx->Register<ContainerTestComponent>("ContainerTestComponent");
            ComponentFactory::Get()->RegisterComponent<ContainerTestComponent>(*ctx, "Test");
            const bool ok = ComponentFactory::Get()->RegisterPersistentDataType(
                TypeInfo<ContainerTestComponent>::RegisteredId(),
                TypeInfoObj<ContainerTestCompData>::Get()->RtInfo(),
                [](const void *, std::vector<ComponentAssetReference> &, std::string &) { return true; });
            SKY_ASSERT(ok);
        }
    };

    class McpEditorTestEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override
        {
            auto *ctx = SerializationContext::Get();
            ASSERT_NE(ctx, nullptr);
            script::ScriptComponent::Reflect(ctx);
            script::ScriptWorldSubSystem::RegisterWorldSubSystem();
            ContainerTestComponent::Reflect(ctx);
            EditorCore::Init();
        }

        void TearDown() override
        {
            EditorCore::Shutdown();
        }
    };

} // namespace

TEST(McpEditorTest, WorldActorPropertyUndoRedoAndAuditLog)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    WorldPtr world(World::CreateWorld());
    world->Init();
    EditorWorldContext::Get()->SetWorld(world.Get(), true);
    EditorCore::GetCommandService().Clear();

    LogService logService;
    logService.Install();

    std::string        lastNotifiedUri;
    EditorHostServices services;
    services.logService = &logService;
    reg->SetResourceNotifier([&](std::string_view uri) { lastNotifiedUri = std::string(uri); });
    EditorHostServiceRegistry::Get()->BindServices(services);

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    const uint64_t revBefore = EditorCore::GetPropertyChanges().GetRevision();

    // 1. Create an actor with TransformComponent + ScriptComponent inside an undoable transaction.
    const auto createRes = CallToolSync(
        "actor_create",
        R"({"name":"McpHero","translation":[1.0,2.0,3.0],"components":["ScriptComponent"]})");
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;

    rapidjson::Document createDoc;
    ASSERT_TRUE(ParseJson(createRes.contentJson, createDoc));
    const std::string actorUuid = createDoc["uuid"].GetString();
    ASSERT_FALSE(actorUuid.empty());
    EXPECT_EQ(lastNotifiedUri, "sky://world/hierarchy");
    EXPECT_GT(EditorCore::GetPropertyChanges().GetRevision(), revBefore);
    EXPECT_TRUE(EditorCore::GetCommandService().CanUndo());

    // 2. Verify hierarchy resource, actor detail resource, and filtered actor query.
    const auto hierRes = ReadResourceSync("sky://world/hierarchy");
    ASSERT_TRUE(hierRes.status.Ok());
    rapidjson::Document hierDoc;
    ASSERT_TRUE(ParseJson(hierRes.content, hierDoc));
    EXPECT_EQ(hierDoc["count"].GetUint64(), 1u);

    const auto detailRes = ReadResourceSync("sky://world/actor/" + actorUuid);
    ASSERT_TRUE(detailRes.status.Ok());
    rapidjson::Document detailDoc;
    ASSERT_TRUE(ParseJson(detailRes.content, detailDoc));
    EXPECT_STREQ(detailDoc["name"].GetString(), "McpHero");
    ASSERT_TRUE(detailDoc["componentData"].HasMember("ScriptComponent"));

    const auto queryRes = CallToolSync("world_query_actors", R"({"nameContains":"hero","componentType":"ScriptComponent"})");
    ASSERT_TRUE(queryRes.status.Ok());
    rapidjson::Document queryDoc;
    ASSERT_TRUE(ParseJson(queryRes.contentJson, queryDoc));
    EXPECT_EQ(queryDoc["count"].GetUint64(), 1u);

    // 3. Edit TransformComponent::translation.x (dotted path) and ScriptComponent::className (persistent data).
    const std::string setTransArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"TransformComponent","property":"translation.x","value":42.5})";
    const auto setTransRes = CallToolSync("component_set_property", setTransArgs);
    ASSERT_TRUE(setTransRes.status.Ok()) << setTransRes.status.message;

    auto *actor = world->GetActorByUuid(Uuid::CreateFromString(actorUuid));
    ASSERT_NE(actor, nullptr);
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 42.5f);
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().y, 2.0f);

    const std::string setScriptArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ScriptComponent","property":"className","value":"HeroController"})";
    const auto setScriptRes = CallToolSync("component_set_property", setScriptArgs);
    ASSERT_TRUE(setScriptRes.status.Ok()) << setScriptRes.status.message;
    EXPECT_EQ(actor->GetComponent<script::ScriptComponent>()->GetData().className, "HeroController");

    // Read back via component_get_property.
    const std::string getScriptArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ScriptComponent","property":"className"})";
    const auto getScriptRes = CallToolSync("component_get_property", getScriptArgs);
    ASSERT_TRUE(getScriptRes.status.Ok());
    rapidjson::Document getScriptDoc;
    ASSERT_TRUE(ParseJson(getScriptRes.contentJson, getScriptDoc));
    EXPECT_STREQ(getScriptDoc["value"].GetString(), "HeroController");

    // 4. Undo reverts ScriptComponent::className, then TransformComponent::translation.x, and Redo restores them.
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_EQ(actor->GetComponent<script::ScriptComponent>()->GetData().className, "");

    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 1.0f);

    ASSERT_TRUE(CallToolSync("editor_redo").status.Ok());
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 42.5f);

    // 5. Delete actor and undo delete restores the exact actor UUID.
    const auto delRes = CallToolSync("actor_delete", std::string(R"({"uuid":")") + actorUuid + R"("})");
    ASSERT_TRUE(delRes.status.Ok()) << delRes.status.message;
    EXPECT_EQ(world->GetActorByUuid(Uuid::CreateFromString(actorUuid)), nullptr);

    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_NE(world->GetActorByUuid(Uuid::CreateFromString(actorUuid)), nullptr);

    // 6. Audit logs were captured by LogService and queryable via logs_query.
    const auto logRes = CallToolSync("logs_query", R"({"tag":"McpAudit","limit":50})");
    ASSERT_TRUE(logRes.status.Ok());
    rapidjson::Document logDoc;
    ASSERT_TRUE(ParseJson(logRes.contentJson, logDoc));
    EXPECT_GE(logDoc["count"].GetUint64(), 4u);

    provider.Unregister(*reg);
    reg->SetResourceNotifier({});
    EditorHostServiceRegistry::Get()->ClearServices();
    logService.Uninstall();
    EditorCore::GetCommandService().Clear();
    EditorWorldContext::Get()->Clear();
}

TEST(McpEditorTest, PieGuardsRejectEditMutationsAndWorldSaveWorksWhenEditing)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    WorldPtr editWorld(World::CreateWorld());
    editWorld->Init();
    auto *existingActor = editWorld->CreateActor("StaticActor");
    ASSERT_NE(existingActor, nullptr);
    EditorWorldContext::Get()->SetWorld(editWorld.Get(), true);
    EditorCore::GetCommandService().Clear();

    PlaySession playSession;
    playSession.SetWorldFactory([]() -> WorldPtr {
        WorldPtr runtimeWorld(World::CreateWorld());
        runtimeWorld->Init();
        return runtimeWorld;
    });

    int                   saveCount = 0;
    EditorHostServices services;
    services.playSession = &playSession;
    services.saveWorld   = [&](std::string &) {
        ++saveCount;
        return true;
    };
    EditorHostServiceRegistry::Get()->BindServices(services);

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // Enter Play-In-Editor.
    const auto playRes = CallToolSync("pie_control", R"({"action":"play"})");
    ASSERT_TRUE(playRes.status.Ok()) << playRes.status.message;
    EXPECT_EQ(playSession.GetState(), PlayState::Playing);

    // Edit world mutations and save must be rejected with CONFLICT_STATE during PIE.
    EXPECT_EQ(CallToolSync("actor_create", R"({"name":"BlockedDuringPie"})").status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_EQ(CallToolSync("editor_undo").status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_EQ(CallToolSync("world_save").status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_EQ(editWorld->GetActors().size(), 1u);

    // Pause still guards the edit world.
    ASSERT_TRUE(CallToolSync("pie_control", R"({"action":"pause"})").status.Ok());
    EXPECT_EQ(playSession.GetState(), PlayState::Paused);
    EXPECT_EQ(CallToolSync("actor_create", R"({"name":"BlockedWhilePaused"})").status.code, McpErrorCode::CONFLICT_STATE);

    // Stop PIE restores editing and world_save succeeds.
    ASSERT_TRUE(CallToolSync("pie_control", R"({"action":"stop"})").status.Ok());
    EXPECT_EQ(playSession.GetState(), PlayState::Editing);
    ASSERT_TRUE(CallToolSync("world_save").status.Ok());
    EXPECT_EQ(saveCount, 1);

    provider.Unregister(*reg);
    reg->SetResourceNotifier({});
    EditorHostServiceRegistry::Get()->ClearServices();
    EditorWorldContext::Get()->Clear();
}

TEST(McpEditorTest, ContainerPropertyRoundTripAndStaleWorldUndoSafety)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    WorldPtr worldA(World::CreateWorld());
    worldA->Init();
    EditorWorldContext::Get()->SetWorld(worldA.Get(), true);
    EditorCore::GetCommandService().Clear();

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    const auto createRes = CallToolSync(
        "actor_create", R"({"name":"Bag","components":["ContainerTestComponent"]})");
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;
    rapidjson::Document createDoc;
    ASSERT_TRUE(ParseJson(createRes.contentJson, createDoc));
    const std::string actorUuid = createDoc["uuid"].GetString();

    // Mutate vector, optional, and map properties via JSON -> Any conversion + Undo/Redo.
    const std::string setScoresArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ContainerTestComponent","property":"scores","value":[10,20,30]})";
    ASSERT_TRUE(CallToolSync("component_set_property", setScoresArgs).status.Ok());

    const std::string setOptArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ContainerTestComponent","property":"subtitle","value":"hello"})";
    ASSERT_TRUE(CallToolSync("component_set_property", setOptArgs).status.Ok());

    const std::string setMapArgs =
        std::string(R"({"actorUuid":")") + actorUuid +
        R"(","componentType":"ContainerTestComponent","property":"weights","value":{"a":3,"b":7}})";
    ASSERT_TRUE(CallToolSync("component_set_property", setMapArgs).status.Ok());

    auto *actor = worldA->GetActorByUuid(Uuid::CreateFromString(actorUuid));
    ASSERT_NE(actor, nullptr);
    const auto &data = actor->GetComponent<ContainerTestComponent>()->GetData();
    ASSERT_EQ(data.scores.size(), 3u);
    EXPECT_EQ(data.scores[2], 30);
    ASSERT_TRUE(data.subtitle.has_value());
    EXPECT_EQ(*data.subtitle, "hello");
    EXPECT_EQ(data.weights.at("b"), 7);

    // Undo map edit reverts weights cleanly.
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_TRUE(actor->GetComponent<ContainerTestComponent>()->GetData().weights.empty());

    // Replace worldA with a brand-new worldB and drop worldA; Undo must fail safely with no UAF.
    WorldPtr worldB(World::CreateWorld());
    worldB->Init();
    EditorWorldContext::Get()->SetWorld(worldB.Get(), true);
    worldA = nullptr;

    const auto staleUndoRes = CallToolSync("editor_undo");
    ASSERT_TRUE(staleUndoRes.status.Ok());
    rapidjson::Document staleUndoDoc;
    ASSERT_TRUE(ParseJson(staleUndoRes.contentJson, staleUndoDoc));
    EXPECT_FALSE(staleUndoDoc["undone"].GetBool());

    provider.Unregister(*reg);
    EditorCore::GetCommandService().Clear();
    EditorWorldContext::Get()->Clear();
}

TEST(McpEditorTest, AssetsProfilerCameraAndAsyncViewportCaptureCancellation)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    FrameProfilerModel profiler;
    FrameProfilerSample sample;
    sample.sequence        = 10;
    sample.frameIntervalMs = 16.0;
    sample.totalCpuMs      = 4.2;
    sample.gpuTotalMs      = 6.5;
    sample.gpuProfileAvailable = true;
    sample.drawCalls       = 128;
    sample.livePasses      = 9;
    sample.gpuPasses.push_back({"ShadowPass", 1.8});
    profiler.PushSample(sample);

    ViewportManager vpManager;
    vpManager.Create(ViewportPresets::EditorViewport("viewport"));
    EditorCamera camera;

    EditorViewportCaptureDone heldCaptureDone;
    bool                      holdNextCapture = false;

    EditorHostServices services;
    services.profilerModel   = &profiler;
    services.viewportManager = &vpManager;
    services.cameraResolver  = [&](std::string_view id) -> EditorCamera * {
        return id == "viewport" ? &camera : nullptr;
    };
    services.captureViewport = [&](std::string_view, uint32_t maxWidth, EditorViewportCaptureDone done) {
        if (holdNextCapture) {
            heldCaptureDone = std::move(done);
            return true;
        }
        done(true, "iVBORw0KGgo=", maxWidth, 720);
        return true;
    };
    EditorHostServiceRegistry::Get()->BindServices(services);

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // 1. Asset search succeeds and writable-mount guard rejects read-only Engine mount mutation.
    const auto searchRes = CallToolSync("asset_search", R"({"limit":10})");
    ASSERT_TRUE(searchRes.status.Ok()) << searchRes.status.message;

    const auto cookAllRes = CallToolSync("asset_cook", R"({"all":true})");
    ASSERT_TRUE(cookAllRes.status.Ok()) << cookAllRes.status.message;

    const auto badMutRes = CallToolSync("asset_mutate", R"({"op":"move","from":"Engine/a.png","to":"Engine/b.png"})");
    EXPECT_EQ(badMutRes.status.code, McpErrorCode::CONFLICT_STATE);

    // 2. Profiler snapshot returns exact metrics.
    const auto profRes = CallToolSync("profiler_snapshot");
    ASSERT_TRUE(profRes.status.Ok());
    rapidjson::Document profDoc;
    ASSERT_TRUE(ParseJson(profRes.contentJson, profDoc));
    EXPECT_TRUE(profDoc["hasSamples"].GetBool());
    EXPECT_EQ(profDoc["drawCalls"].GetUint(), 128u);
    EXPECT_EQ(profDoc["livePasses"].GetUint(), 9u);
    ASSERT_EQ(profDoc["gpuPasses"].Size(), 1u);
    EXPECT_STREQ(profDoc["gpuPasses"][0]["label"].GetString(), "ShadowPass");

    // 3. Camera update mutates bound EditorCamera.
    const auto camRes = CallToolSync("viewport_set_camera",
                                     R"({"viewportId":"viewport","position":[5.0,6.0,7.0],"yaw":1.25,"pitch":-0.5})");
    ASSERT_TRUE(camRes.status.Ok());
    EXPECT_FLOAT_EQ(camera.position.x, 5.0f);
    EXPECT_FLOAT_EQ(camera.position.y, 6.0f);
    EXPECT_FLOAT_EQ(camera.position.z, 7.0f);
    EXPECT_FLOAT_EQ(camera.yaw, 1.25f);
    EXPECT_FLOAT_EQ(camera.pitch, -0.5f);

    // 4. Async viewport_capture succeeds with a standard MCP image content block + metadata block.
    const auto capRes = CallToolSync("viewport_capture", R"({"viewportId":"viewport","maxWidth":640})");
    ASSERT_TRUE(capRes.status.Ok()) << capRes.status.message;
    ASSERT_EQ(capRes.content.size(), 2u);
    EXPECT_EQ(capRes.content[0].kind, McpContentKind::IMAGE);
    EXPECT_EQ(capRes.content[0].mimeType, "image/png");
    EXPECT_EQ(capRes.content[0].textOrBase64, "iVBORw0KGgo=");
    EXPECT_EQ(capRes.content[1].kind, McpContentKind::TEXT);
    rapidjson::Document capDoc;
    ASSERT_TRUE(ParseJson(capRes.contentJson, capDoc));
    EXPECT_EQ(capDoc["width"].GetUint(), 640u);

    // 5. In-flight async viewport_capture is cancelled cleanly with CANCELLED on provider teardown.
    holdNextCapture = true;
    McpToolDesc    capDesc;
    McpToolHandler capHandler;
    ASSERT_TRUE(reg->FindTool("viewport_capture", capDesc, capHandler));
    McpToolInvocation capInv;
    capInv.toolName      = "viewport_capture";
    capInv.argumentsJson = R"({"viewportId":"viewport","maxWidth":640})";
    capInv.activeTier    = McpPermissionTier::READ_ONLY;

    std::atomic<int> completionCount{0};
    McpErrorCode     cancelledCode = McpErrorCode::OK;
    capHandler(capInv, [&](McpToolResult res) {
        cancelledCode = res.status.code;
        completionCount.fetch_add(1, std::memory_order_acq_rel);
    });
    EXPECT_EQ(completionCount.load(std::memory_order_acquire), 0);

    provider.Unregister(*reg);
    EXPECT_EQ(completionCount.load(std::memory_order_acquire), 1);
    EXPECT_EQ(cancelledCode, McpErrorCode::CANCELLED);

    // Late host callback after teardown must be a safe no-op.
    if (heldCaptureDone) {
        heldCaptureDone(true, "late", 640, 480);
    }
    EXPECT_EQ(completionCount.load(std::memory_order_acquire), 1);

    reg->SetResourceNotifier({});
    EditorHostServiceRegistry::Get()->ClearServices();
}

TEST(McpEditorTest, LayeredSceneDocumentRoutingUndoAndSave)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    namespace fs           = std::filesystem;
    const fs::path tempDir = fs::temp_directory_path() / ("sky_mcp_layered_" + Uuid::Create().ToString());
    std::error_code ec;
    fs::remove_all(tempDir, ec);
    fs::create_directories(tempDir, ec);
    const fs::path scenePath = tempDir / "Demo.world";

    std::unique_ptr<sky::scene::SceneStage> createdStage;
    ASSERT_TRUE(sky::scene::SceneStage::Create(scenePath.string(), createdStage, true))
        << "Failed to create layered scene";
    createdStage.reset();

    SceneDocumentOpenContext openCtx{};
    openCtx.projectDirectory = tempDir.string();
    openCtx.path             = scenePath.string();
    auto doc           = std::make_shared<LayeredSceneDocument>(openCtx);
    ASSERT_TRUE(doc->Load()) << doc->GetLastError();
    ASSERT_NE(doc->GetWorld(), nullptr);

    EditorWorldContext::Get()->SetWorld(doc->GetWorld(), false);
    EditorCore::GetCommandService().Clear();

    EditorHostServices services;
    services.activeSceneDocument = [&]() -> SceneDocument * { return doc.get(); };
    EditorHostServiceRegistry::Get()->BindServices(services);

    McpEditorProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // 1. sky://editor/state reports editable=true via activeSceneDocument even when EditorWorldContext is projection-only.
    const auto stateRes = ReadResourceSync("sky://editor/state");
    ASSERT_TRUE(stateRes.status.Ok()) << stateRes.status.message;
    rapidjson::Document stateDoc;
    ASSERT_TRUE(ParseJson(stateRes.content, stateDoc));
    EXPECT_TRUE(stateDoc["hasWorld"].GetBool());
    EXPECT_TRUE(stateDoc["editable"].GetBool());

    // 2. actor_create routes through LayeredSceneDocument (incremental sync, no full rebuild).
    const uint64_t genBefore = doc->GetProjectionGeneration();
    const auto     createRes = CallToolSync(
        "actor_create",
        R"({"name":"McpLayeredHero","translation":[3.0,4.0,5.0],"components":["ContainerTestComponent"]})");
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;
    EXPECT_EQ(doc->GetProjectionGeneration(), genBefore);
    EXPECT_TRUE(doc->IsDirty());

    rapidjson::Document createDoc;
    ASSERT_TRUE(ParseJson(createRes.contentJson, createDoc));
    const std::string actorUuidStr = createDoc["uuid"].GetString();
    const Uuid        actorUuid    = Uuid::CreateFromString(actorUuidStr);
    auto             *actor        = doc->GetWorld()->GetActorByUuid(actorUuid);
    ASSERT_NE(actor, nullptr);
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 3.0f);

    // 3. component_set_property routes through LayeredSceneDocument for Transform and persistent data.
    const auto setTransRes = CallToolSync(
        "component_set_property",
        std::string(R"({"actorUuid":")") + actorUuidStr +
            R"(","componentType":"TransformComponent","property":"translation.x","value":12.5})");
    ASSERT_TRUE(setTransRes.status.Ok()) << setTransRes.status.message;
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 12.5f);

    const auto setSubRes = CallToolSync(
        "component_set_property",
        std::string(R"({"actorUuid":")") + actorUuidStr +
            R"(","componentType":"ContainerTestComponent","property":"subtitle","value":"LayeredBot"})");
    ASSERT_TRUE(setSubRes.status.Ok()) << setSubRes.status.message;
    ASSERT_TRUE(actor->GetComponent<ContainerTestComponent>()->GetData().subtitle.has_value());
    EXPECT_EQ(*actor->GetComponent<ContainerTestComponent>()->GetData().subtitle, "LayeredBot");
    EXPECT_EQ(doc->GetProjectionGeneration(), genBefore);

    // 4. Undo reverts property edit and restores original value cleanly.
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_FALSE(actor->GetComponent<ContainerTestComponent>()->GetData().subtitle.has_value());
    ASSERT_TRUE(CallToolSync("editor_redo").status.Ok());
    ASSERT_TRUE(actor->GetComponent<ContainerTestComponent>()->GetData().subtitle.has_value());
    EXPECT_EQ(*actor->GetComponent<ContainerTestComponent>()->GetData().subtitle, "LayeredBot");

    // 5. Save persists changes to the edit-target sublayer and reloads identically.
    ASSERT_TRUE(doc->Save()) << doc->GetLastError();
    EXPECT_FALSE(doc->IsDirty());
    std::unique_ptr<sky::scene::SceneStage> reloaded;
    ASSERT_TRUE(sky::scene::SceneStage::Open(scenePath.string(), reloaded));
    const std::string reloadedPath = reloaded->FindPrimPathByUuid(actorUuid);
    ASSERT_FALSE(reloadedPath.empty());
    sky::scene::ComposedPrim reloadedPrim;
    ASSERT_TRUE(reloaded->ReadPrim(reloadedPath, reloadedPrim));
    EXPECT_EQ(reloadedPrim.name, "McpLayeredHero");
    EXPECT_FLOAT_EQ(reloadedPrim.transform.local.translation.x, 12.5f);

    // 6. actor_delete routes through LayeredSceneDocument and can be undone.
    const auto delRes = CallToolSync("actor_delete", std::string(R"({"uuid":")") + actorUuidStr + R"("})");
    ASSERT_TRUE(delRes.status.Ok()) << delRes.status.message;
    EXPECT_EQ(doc->GetWorld()->GetActorByUuid(actorUuid), nullptr);
    ASSERT_TRUE(CallToolSync("editor_undo").status.Ok());
    EXPECT_NE(doc->GetWorld()->GetActorByUuid(actorUuid), nullptr);

    provider.Unregister(*reg);
    EditorHostServiceRegistry::Get()->ClearServices();
    EditorWorldContext::Get()->SetWorld(nullptr, false);
    doc.reset();
    fs::remove_all(tempDir, ec);
}

int main(int argc, char *argv[])
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new McpEditorTestEnvironment());
    return RUN_ALL_TESTS();
}
