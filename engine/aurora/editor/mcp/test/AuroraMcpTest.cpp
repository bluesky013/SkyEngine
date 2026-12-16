//
// Unit tests for Aurora-owned MCP tools (Aurora.Editor.Mcp.Static):
// material_inspect, material_create_instance (schema-validated + cookable .mati),
// model_create_procedural (including SceneDocument spawnActor + Undo),
// model_edit_procedural (UUID-preserving), and model_import.
//

#include <gtest/gtest.h>

#include <aurora/adaptor/assets/AuroraAssetReflection.h>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MaterialInstanceAsset.h>
#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/adaptor/components/AuroraComponentData.h>
#include <aurora/cook/material/AuroraMaterialInstanceBuilder.h>
#include <aurora/cook/mesh/AuroraProceduralMeshBuilder.h>
#include <aurora/editor/AuroraMcpProvider.h>
#include <core/archive/MemoryStreamArchive.h>
#include <core/file/FileSystem.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/extension/EditorHostServices.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <mcp/McpRegistry.h>
#include <rapidjson/document.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::editor;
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
            return McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "tool did not complete"));
        }
        return captured;
    }

    class TestStaticMeshComponent final : public ComponentAdaptor<StaticMeshComponentData> {
    public:
        COMPONENT_RUNTIME_INFO(TestStaticMeshComponent)

        static void Reflect(SerializationContext *ctx)
        {
            ctx->Register<TestStaticMeshComponent>("StaticMeshComponent");
            ComponentFactory::Get()->RegisterComponent<TestStaticMeshComponent>(*ctx, "Aurora");
        }
    };

    class TestAuroraSceneDocument final : public SceneDocument, public IEditorPropertySource {
    public:
        TestAuroraSceneDocument() : SceneDocument("aurora_scene.usda")
        {
            world = World::CreateWorld();
            world->Init();
        }

        World             *GetWorld() const override { return world.Get(); }
        WorldPtr           CreatePlayWorld() override { return {}; }
        const std::string &GetLastError() const override { return lastError; }
        bool               IsReadOnly() const override { return readOnly; }
        std::string        GetReadOnlyReason() const override { return readOnlyReason; }

        IEditorPropertySource *GetPropertySource() override { return this; }
        bool                   AllowsStructuralEditing() const override { return !readOnly; }
        bool                   AllowsDirectWorldEditing() const override { return false; }
        bool                   SupportsStructureCommands() const override { return !readOnly; }
        uint64_t               GetEditRevision() const override { return revision; }

        bool ReadTransform(const Uuid &entity, SceneTransformState &out) const override
        {
            auto *a = world->GetActorByUuid(entity);
            if (a == nullptr) {
                return false;
            }
            out             = {};
            out.entity      = entity;
            out.incarnation = a->GetIncarnation();
            out.revision    = revision;
            if (auto *tr = a->GetComponent<TransformComponent>(); tr != nullptr) {
                out.local = tr->GetLocalTransform();
            }
            return true;
        }

        bool CanStructure(const SceneStructureRequest &) const override { return !readOnly; }

        UndoCommandPtr MakeStructureCommand(const SceneStructureRequest &request) override
        {
            if (readOnly || request.operation != SceneStructureOperation::CREATE) {
                return {};
            }
            struct CreateCmd final : public UndoCommand {
                TestAuroraSceneDocument *doc;
                SceneStructureRequest    req;
                std::unique_ptr<Actor>   detached;
                CreateCmd(TestAuroraSceneDocument *d, SceneStructureRequest r)
                    : UndoCommand("TestAuroraDoc:Create"), doc(d), req(std::move(r))
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool TryDo() override
                {
                    if (detached == nullptr) {
                        detached = std::make_unique<Actor>(req.createdEntity);
                        detached->SetName(req.name);
                        detached->AddComponent<TransformComponent>();
                    }
                    ++doc->revision;
                    return doc->world->TryAttachToWorld(detached) != nullptr;
                }
                bool TryUndo() override
                {
                    auto *a = doc->world->GetActorByUuid(req.createdEntity);
                    if (a == nullptr) {
                        return false;
                    }
                    detached = doc->world->DetachFromWorld(a);
                    ++doc->revision;
                    return detached != nullptr;
                }
            };
            return std::make_unique<CreateCmd>(this, request);
        }

        UndoCommandPtr MakeTransformCommand(const SceneTransformState &expected, const Transform &after) override
        {
            struct TrCmd final : public UndoCommand {
                TestAuroraSceneDocument *doc;
                Uuid                     entity;
                Transform                before;
                Transform                after;
                TrCmd(TestAuroraSceneDocument *d, Uuid id, Transform b, Transform a)
                    : UndoCommand("TestAuroraDoc:Tr"), doc(d), entity(id), before(b), after(a)
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool Apply(const Transform &t)
                {
                    auto *a  = doc->world->GetActorByUuid(entity);
                    auto *tr = a != nullptr ? a->GetComponent<TransformComponent>() : nullptr;
                    if (tr == nullptr) {
                        return false;
                    }
                    tr->SetLocalTransform(t);
                    return true;
                }
                bool TryDo() override { return Apply(after); }
                bool TryUndo() override { return Apply(before); }
            };
            return std::make_unique<TrCmd>(this, expected.entity, expected.local, after);
        }

        bool CanComponent(const SceneComponentRequest &) const override { return !readOnly; }

        UndoCommandPtr MakeComponentCommand(const SceneComponentRequest &request) override
        {
            if (readOnly || request.operation != SceneComponentOperation::ADD) {
                return {};
            }
            struct AddCompCmd final : public UndoCommand {
                TestAuroraSceneDocument *doc;
                SceneComponentRequest    req;
                Actor::ComponentPtr      detached;
                AddCompCmd(TestAuroraSceneDocument *d, SceneComponentRequest r)
                    : UndoCommand("TestAuroraDoc:AddComp"), doc(d), req(std::move(r))
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool TryDo() override
                {
                    auto *a = doc->world->GetActorByUuid(req.entity);
                    if (a == nullptr || a->HasComponent(req.componentType)) {
                        return false;
                    }
                    if (detached == nullptr) {
                        detached = ComponentFactory::Get()->Create(req.componentType);
                    }
                    return detached != nullptr && a->AttachComponent(detached);
                }
                bool TryUndo() override
                {
                    auto *a = doc->world->GetActorByUuid(req.entity);
                    if (a == nullptr) {
                        return false;
                    }
                    detached = a->DetachComponent(req.componentType);
                    return detached != nullptr;
                }
            };
            return std::make_unique<AddCompCmd>(this, request);
        }

        std::vector<PropertyObject> Resolve(const Uuid &selection) const override
        {
            std::vector<PropertyObject> out;
            auto                       *a = world->GetActorByUuid(selection);
            if (a == nullptr) {
                return out;
            }
            if (auto *sm = a->GetComponent<TestStaticMeshComponent>(); sm != nullptr) {
                const auto *node = GetTypeNode(sm->GetPersistentDataType());
                out.push_back(PropertyObject{sm->GetPersistentData(), node, "StaticMeshComponent", {}, sm->GetTypeId()});
            }
            return out;
        }

        UndoCommandPtr MakeEditCommand(const Uuid &id, const PropertyDescriptor &prop, Any value) override
        {
            struct EditCmd final : public UndoCommand {
                TestAuroraSceneDocument *doc;
                Uuid                     entity;
                Uuid                     compType;
                std::string              field;
                Any                      oldVal;
                Any                      newVal;
                EditCmd(TestAuroraSceneDocument *d, Uuid e, Uuid c, std::string f, Any o, Any n)
                    : UndoCommand("TestAuroraDoc:Prop"), doc(d), entity(e), compType(c), field(std::move(f)), oldVal(std::move(o)), newVal(std::move(n))
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool Apply(const Any &v)
                {
                    auto *a = doc->world->GetActorByUuid(entity);
                    auto *c = a != nullptr ? a->GetComponent(compType) : nullptr;
                    if (c == nullptr) {
                        return false;
                    }
                    std::string err;
                    return c->SetPersistentField(field, v, &err);
                }
                bool TryDo() override { return Apply(newVal); }
                bool TryUndo() override { return Apply(oldVal); }
            };
            return std::make_unique<EditCmd>(this, id, prop.GetComponentTypeId(), prop.GetName(), prop.GetValue(), std::move(value));
        }

        WorldPtr    world;
        bool        readOnly = false;
        std::string readOnlyReason;
        std::string lastError;
        uint64_t    revision = 1;
    };

    class AuroraMcpTestEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override
        {
            auto *ctx = SerializationContext::Get();
            ASSERT_NE(ctx, nullptr);
            RegisterAuroraAssetTypes(ctx);
            TestStaticMeshComponent::Reflect(ctx);
            EditorCore::Init();
        }

        void TearDown() override
        {
            EditorCore::Shutdown();
        }
    };

} // namespace

TEST(AuroraMcpTest, MaterialInspectAndTypedInstanceCookRoundTrip)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    const std::filesystem::path tempRoot =
        std::filesystem::temp_directory_path() / ("sky_aurora_mcp_mat_" + Uuid::Create().ToString());
    std::filesystem::create_directories(tempRoot / "workspace");
    std::filesystem::create_directories(tempRoot / "products");

    auto         *db            = AssetDataBase::Get();
    const auto    prevWorkspace = db->GetWorkSpaceFs();
    FileSystemPtr wsFs          = new NativeFileSystem(tempRoot / "workspace");
    FileSystemPtr prodFs        = new NativeFileSystem(tempRoot / "products");
    db->SetWorkSpaceFs(wsFs);
    EditorAssetCatalog::Get()->Refresh();

    AuroraMcpProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // 1. Author a valid parent .mat via Aurora's MaterialAssetData JSON codec and register it in Project mount.
    MaterialAssetData parentMat;
    MaterialTechniqueData tech;
    tech.tag                          = "forward";
    tech.program.vertex.relativePath   = "shaders/pbr.vert.hlsl";
    tech.program.vertex.entry          = "VSMain";
    tech.program.fragment.relativePath = "shaders/pbr.frag.hlsl";
    tech.program.fragment.entry        = "PSMain";
    parentMat.techniques.push_back(tech);
    parentMat.properties.push_back({"baseColor", MaterialPropertyType::FLOAT4, Vector4(1.0f, 1.0f, 1.0f, 1.0f)});
    parentMat.properties.push_back({"roughness", MaterialPropertyType::FLOAT, 0.5f});
    parentMat.properties.push_back({"useNormal", MaterialPropertyType::BOOL, false});
    parentMat.properties.push_back({"albedoTex", MaterialPropertyType::TEXTURE2D, Uuid{}});

    OMemoryArchive matMem;
    {
        JsonOutputArchive outAr(matMem);
        outAr.SaveValueObject(parentMat);
    }
    Uuid       parentMatUuid;
    const auto saveParentSt = AssetMutationService::Get()->SaveGeneratedSource(
        "Project/Materials/pbr.mat", Uuid{}, std::string_view(matMem.Data(), matMem.Size()), parentMatUuid);
    ASSERT_TRUE(static_cast<bool>(saveParentSt)) << saveParentSt.message;

    // 2. material_inspect reads .mat and exposes techniques + exact typed properties.
    const auto inspMatRes = CallToolSync("material_inspect", std::string(R"({"assetUuid":")") + parentMatUuid.ToString() + R"("})");
    ASSERT_TRUE(inspMatRes.status.Ok()) << inspMatRes.status.message;
    rapidjson::Document inspDoc;
    ASSERT_TRUE(ParseJson(inspMatRes.contentJson, inspDoc));
    EXPECT_STREQ(inspDoc["kind"].GetString(), "material");
    ASSERT_EQ(inspDoc["properties"].Size(), 4u);
    EXPECT_STREQ(inspDoc["properties"][0]["name"].GetString(), "baseColor");
    EXPECT_STREQ(inspDoc["properties"][0]["type"].GetString(), "float4");

    // 3. Schema enforcement rejects unknown properties, type mismatches, and untyped properties on unknown parent.
    const auto unknownPropRes = CallToolSync(
        "material_create_instance",
        std::string(R"({"path":"Project/Materials/bad1","materialUuid":")") + parentMatUuid.ToString() +
            R"(","properties":{"nonExistent":1.0},"cook":false})");
    EXPECT_EQ(unknownPropRes.status.code, McpErrorCode::INVALID_REQUEST);

    const auto mismatchRes = CallToolSync(
        "material_create_instance",
        std::string(R"({"path":"Project/Materials/bad2","materialUuid":")") + parentMatUuid.ToString() +
            R"(","properties":[{"name":"roughness","type":"int","value":3}],"cook":false})");
    EXPECT_EQ(mismatchRes.status.code, McpErrorCode::INVALID_REQUEST);

    const Uuid unregisteredParent = Uuid::Create();
    const auto untypedOfflineRes  = CallToolSync(
        "material_create_instance",
        std::string(R"({"path":"Project/Materials/bad3","materialUuid":")") + unregisteredParent.ToString() +
            R"(","properties":{"roughness":0.4},"cook":false})");
    EXPECT_EQ(untypedOfflineRes.status.code, McpErrorCode::INVALID_REQUEST);

    // 4. Valid schema-checked material_create_instance writes canonical .mati JSON and cooks with AuroraMaterialInstanceBuilder!
    const Uuid        texUuid = Uuid::Create();
    const std::string matInstArgs =
        std::string(R"({"path":"Project/Materials/oak","materialUuid":")") + parentMatUuid.ToString() +
        R"(","properties":[)" +
        R"({"name":"baseColor","value":[0.6,0.4,0.2,1.0]},)" +
        R"({"name":"roughness","value":0.35},)" +
        R"({"name":"useNormal","value":true},)" +
        R"({"name":"albedoTex","value":")" + texUuid.ToString() + R"("})" +
        R"(],"cook":false})";
    const auto instRes = CallToolSync("material_create_instance", matInstArgs);
    ASSERT_TRUE(instRes.status.Ok()) << instRes.status.message;
    rapidjson::Document instDoc;
    ASSERT_TRUE(ParseJson(instRes.contentJson, instDoc));
    const Uuid instUuid = Uuid::CreateFromString(instDoc["uuid"].GetString());
    EXPECT_TRUE(instDoc["validatedAgainstParent"].GetBool());
    EXPECT_EQ(instDoc["propertyCount"].GetUint64(), 4u);

    // material_inspect on the created .mati returns overrides + parentProperties.
    const auto inspMatiRes = CallToolSync("material_inspect", R"({"path":"Project/Materials/oak.mati"})");
    ASSERT_TRUE(inspMatiRes.status.Ok()) << inspMatiRes.status.message;
    rapidjson::Document matiInspDoc;
    ASSERT_TRUE(ParseJson(inspMatiRes.contentJson, matiInspDoc));
    EXPECT_STREQ(matiInspDoc["kind"].GetString(), "material_instance");
    EXPECT_EQ(matiInspDoc["properties"].Size(), 4u);
    ASSERT_TRUE(matiInspDoc.HasMember("parentProperties"));
    EXPECT_EQ(matiInspDoc["parentProperties"].Size(), 4u);

    // Cook the emitted .mati through real AuroraMaterialInstanceBuilder to verify wire compatibility!
    auto *manager = AssetManager::Get();
    manager->AddAssetProductBundle(new HashedAssetBundle(prodFs, "aurora_mcp_mat_test"));

    AssetBuildRequest req;
    req.file            = wsFs->OpenFile(FilePath("Materials/oak.mati"));
    req.assetInfo       = new AssetSourceInfo();
    req.assetInfo->uuid = instUuid;
    req.assetInfo->path = FilePath("Materials/oak.mati");
    req.assetInfo->ext  = ".mati";
    req.target          = "aurora_mcp_mat_test";
    req.bundle          = "aurora_mcp_mat_test";
    ASSERT_NE(req.file, nullptr);

    AuroraMaterialInstanceBuilder matiBuilder;
    AssetBuildResult              buildRes;
    matiBuilder.Request(req, buildRes);
    ASSERT_EQ(buildRes.retCode, AssetBuildRetCode::SUCCESS) << buildRes.error;

    // Corrupted .mati source (mismatched property type/value) must be rejected by material_inspect.
    {
        Uuid badMatiUuid;
        const std::string corruptMati =
            R"({"material":")" + parentMatUuid.ToString() + R"(","properties":[{"name":"roughness","type":0,"value":{"index":0,"value":"not_a_float"}}]})";
        ASSERT_TRUE(static_cast<bool>(
            AssetMutationService::Get()->SaveGeneratedSource("Project/Materials/corrupt.mati", Uuid{}, corruptMati, badMatiUuid)));
        const auto badInsp = CallToolSync("material_inspect", std::string(R"({"assetUuid":")") + badMatiUuid.ToString() + R"("})");
        EXPECT_EQ(badInsp.status.code, McpErrorCode::INVALID_REQUEST);
    }

    // Read-only Engine mount write must be rejected.
    const auto roRes = CallToolSync(
        "material_create_instance",
        std::string(R"({"path":"Engine/Materials/ro.mati","materialUuid":")") + parentMatUuid.ToString() + R"(","cook":false})");
    EXPECT_EQ(roRes.status.code, McpErrorCode::CONFLICT_STATE);

    provider.Unregister(*reg);
    db->SetWorkSpaceFs(prevWorkspace);
    EditorAssetCatalog::Get()->Refresh();
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
}

TEST(AuroraMcpTest, ProceduralModelCreateEditImportAndSceneDocumentSpawnUndo)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    const std::filesystem::path tempRoot =
        std::filesystem::temp_directory_path() / ("sky_aurora_mcp_model_" + Uuid::Create().ToString());
    std::filesystem::create_directories(tempRoot / "workspace");
    std::filesystem::create_directories(tempRoot / "products");
    std::filesystem::create_directories(tempRoot / "external");

    auto         *db            = AssetDataBase::Get();
    const auto    prevWorkspace = db->GetWorkSpaceFs();
    FileSystemPtr wsFs          = new NativeFileSystem(tempRoot / "workspace");
    FileSystemPtr prodFs        = new NativeFileSystem(tempRoot / "products");
    db->SetWorkSpaceFs(wsFs);
    EditorAssetCatalog::Get()->Refresh();

    TestAuroraSceneDocument sceneDoc;
    EditorWorldContext::Get()->SetWorld(sceneDoc.GetWorld(), false);
    EditorCore::GetCommandService().Clear();

    int                afterEditCount = 0;
    EditorHostServices services;
    services.getSceneDocument = [&]() -> SceneDocument * { return &sceneDoc; };
    services.afterSceneEdit   = [&](bool) { ++afterEditCount; };
    EditorHostServiceRegistry::Get()->BindServices(services);

    AuroraMcpProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // 1. model_create_procedural with spawnActor=true creates .skymesh AND spawns StaticMeshComponent via SceneDocument!
    const Uuid        matUuid = Uuid::Create();
    const std::string createArgs =
        std::string(R"({
          "path": "Project/Models/bench",
          "cook": false,
          "spawnActor": true,
          "actorName": "BenchActor",
          "translation": [2.0, 0.0, -3.0],
          "materialUuid": ")") +
        matUuid.ToString() + R"(",
          "recipe": {
            "version": 1,
            "pivot": "bottom_center",
            "materials": [{ "name": "oak", "assetUuid": ")" +
        matUuid.ToString() + R"(" }],
            "nodes": [
              { "id": "seat", "op": "box", "size": [1.2, 0.1, 0.4], "transform": { "translation": [0, 0.45, 0] }, "material": "oak" }
            ]
          }
        })";
    const auto createRes = CallToolSync("model_create_procedural", createArgs);
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;
    rapidjson::Document createDoc;
    ASSERT_TRUE(ParseJson(createRes.contentJson, createDoc));
    const Uuid meshUuid  = Uuid::CreateFromString(createDoc["uuid"].GetString());
    const Uuid actorUuid = Uuid::CreateFromString(createDoc["actorUuid"].GetString());
    EXPECT_GT(createDoc["vertexCount"].GetUint(), 0u);
    EXPECT_GT(createDoc["triangleCount"].GetUint(), 0u);
    EXPECT_NEAR(createDoc["boundsMin"][1].GetDouble(), 0.0, 1e-4);
    EXPECT_GT(afterEditCount, 0);

    auto *spawned = sceneDoc.GetWorld()->GetActorByUuid(actorUuid);
    ASSERT_NE(spawned, nullptr);
    EXPECT_EQ(spawned->GetName(), "BenchActor");
    EXPECT_FLOAT_EQ(spawned->GetComponent<TransformComponent>()->GetLocalTranslation().x, 2.0f);
    auto *smComp = spawned->GetComponent<TestStaticMeshComponent>();
    ASSERT_NE(smComp, nullptr);
    EXPECT_EQ(smComp->GetData().mesh, meshUuid);
    EXPECT_EQ(smComp->GetData().material, matUuid);

    // Undo removes spawned actor cleanly; Redo brings it back with bound mesh UUID.
    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_EQ(sceneDoc.GetWorld()->GetActorByUuid(actorUuid), nullptr);
    ASSERT_TRUE(EditorCore::GetCommandService().Redo());
    ASSERT_NE(sceneDoc.GetWorld()->GetActorByUuid(actorUuid), nullptr);
    EXPECT_EQ(sceneDoc.GetWorld()->GetActorByUuid(actorUuid)->GetComponent<TestStaticMeshComponent>()->GetData().mesh, meshUuid);

    // 2. model_edit_procedural patches node and preserves exact mesh UUID.
    const std::string editArgs = std::string(R"({
      "assetUuid": ")") + meshUuid.ToString() + R"(",
      "cook": false,
      "patch": {
        "upsertNodes": [
          { "id": "backrest", "op": "box", "size": [1.2, 0.4, 0.06], "transform": { "translation": [0, 0.7, -0.17] }, "material": "oak" }
        ]
      }
    })";
    const auto editRes = CallToolSync("model_edit_procedural", editArgs);
    ASSERT_TRUE(editRes.status.Ok()) << editRes.status.message;
    rapidjson::Document editDoc;
    ASSERT_TRUE(ParseJson(editRes.contentJson, editDoc));
    EXPECT_EQ(Uuid::CreateFromString(editDoc["uuid"].GetString()), meshUuid);
    EXPECT_GT(editDoc["triangleCount"].GetUint(), createDoc["triangleCount"].GetUint());

    // 3. Cook patched .skymesh end-to-end with AuroraProceduralMeshBuilder!
    auto *manager = AssetManager::Get();
    manager->AddAssetProductBundle(new HashedAssetBundle(prodFs, "aurora_mcp_mesh_test"));
    AssetBuildRequest meshReq;
    meshReq.file            = wsFs->OpenFile(FilePath("Models/bench.skymesh"));
    meshReq.assetInfo       = new AssetSourceInfo();
    meshReq.assetInfo->uuid = meshUuid;
    meshReq.assetInfo->path = FilePath("Models/bench.skymesh");
    meshReq.assetInfo->ext  = ".skymesh";
    meshReq.target          = "aurora_mcp_mesh_test";
    meshReq.bundle          = "aurora_mcp_mesh_test";
    ASSERT_NE(meshReq.file, nullptr);

    AuroraProceduralMeshBuilder meshBuilder;
    AssetBuildResult            meshBuildRes;
    meshBuilder.Request(meshReq, meshBuildRes);
    ASSERT_EQ(meshBuildRes.retCode, AssetBuildRetCode::SUCCESS) << meshBuildRes.error;

    // 4. Read-only SceneDocument rejects spawnActor BEFORE touching disk (no orphan file).
    sceneDoc.readOnly       = true;
    sceneDoc.readOnlyReason = "read-only legacy scene";
    const auto roSpawnRes   = CallToolSync(
        "model_create_procedural",
        R"({"path":"Project/Models/orphan","cook":false,"spawnActor":true,"recipe":{"version":1,"nodes":[{"id":"b","op":"box","size":[1,1,1]}]}})");
    EXPECT_EQ(roSpawnRes.status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_FALSE(std::filesystem::exists(tempRoot / "workspace" / "Models" / "orphan.skymesh"));

    // 5. model_import rejects unsupported extension and imports .obj into writable Project mount.
    const auto objPath = tempRoot / "external" / "tri.obj";
    {
        std::ofstream f(objPath, std::ios::binary | std::ios::trunc);
        f << "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    }
    EXPECT_EQ(CallToolSync("model_import", R"({"sourceFile":"/tmp/x.txt","destPath":"Project/Models/x.txt","cook":false})").status.code,
              McpErrorCode::INVALID_REQUEST);
    const auto impRes = CallToolSync(
        "model_import",
        std::string(R"({"sourceFile":")") + objPath.generic_string() + R"(","destPath":"Project/Models/tri.obj","cook":false})");
    ASSERT_TRUE(impRes.status.Ok()) << impRes.status.message;

    provider.Unregister(*reg);
    EditorCore::GetCommandService().Clear();
    EditorWorldContext::Get()->Clear();
    EditorHostServiceRegistry::Get()->ClearServices();
    db->SetWorkSpaceFs(prevWorkspace);
    EditorAssetCatalog::Get()->Refresh();
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
}

int main(int argc, char *argv[])
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new AuroraMcpTestEnvironment());
    return RUN_ALL_TESTS();
}
