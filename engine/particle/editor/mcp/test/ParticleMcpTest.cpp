#include <gtest/gtest.h>

#include <core/file/FileSystem.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/extension/EditorHostServices.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <mcp/McpRegistry.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/assets/ParticleReflectJson.h>
#include <particle/builder/ParticleEffectBuilder.h>
#include <particle/editor/ParticleMcpProvider.h>
#include <particle/world/ParticleComponent.h>
#include <particle/world/ParticleSystem.h>
#include <particle/world/ParticleWorldConfig.h>
#include <rapidjson/document.h>

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

using namespace sky;
using namespace sky::editor;
using namespace sky::mcp;
using namespace sky::particle;
using namespace sky::particle::editor;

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
        if (reg == nullptr || !reg->FindTool(toolName, desc, handler))
            return McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "tool not found"));
        McpToolResult result;
        bool          called = false;
        handler(McpToolInvocation{1, std::string(toolName), std::move(argsJson), McpPermissionTier::ASSET_AND_CONSOLE},
                [&](McpToolResult r) {
                    result = std::move(r);
                    called = true;
                });
        if (!called)
            return McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "tool did not invoke continuation"));
        return result;
    }

    McpResourceResult ReadResourceSync(std::string_view uri)
    {
        auto *reg = McpRegistry::Get();
        if (reg == nullptr)
            return McpResourceResult::FromError(std::string(uri), McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "registry missing"));
        McpResourceDesc                              desc;
        McpResourceHandler                           handler;
        std::unordered_map<std::string, std::string> params;
        if (!reg->ResolveResource(uri, desc, handler, params))
            return McpResourceResult::FromError(std::string(uri), McpStatus::Error(McpErrorCode::NOT_FOUND, "resource not found"));
        return handler(McpResourceReadRequest{1, std::string(uri), std::move(params), McpPermissionTier::READ_ONLY});
    }

    class ParticleMcpTestEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override
        {
            auto *ctx = SerializationContext::Get();
            ASSERT_TRUE(RegisterParticleAssets(ctx));
            ASSERT_TRUE(RegisterParticleWorldConfig(ctx));
            ParticleComponent::Reflect(ctx);
            RegisterParticleBuilder();

            auto &subReg = WorldSubSystemRegistry::Get();
            if (!subReg.IsRegistered(Name("Particle"))) {
                if (const auto *schema = subReg.GetPersistentSchema(Name("Particle"), false); schema != nullptr) {
                    auto registration    = *schema;
                    registration.factory = [](World &, const Any &config) -> std::unique_ptr<IWorldSubSystem> {
                        const auto *value = config.GetAsConst<ParticleWorldConfig>();
                        auto        sys   = std::make_unique<ParticleSystem>();
                        if (!sys->SetConfig(value ? *value : ParticleWorldConfig{}))
                            return {};
                        return sys;
                    };
                    subReg.Register(Name("Particle"), std::move(registration));
                }
            }
        }
    };

    class ParticleMcpFixture : public ::testing::Test {
    protected:
        void SetUp() override
        {
            std::error_code ec;
            root = std::filesystem::temp_directory_path(ec) / ("sky-particle-mcp-" + Uuid::Create().ToString());
            ASSERT_FALSE(ec);
            std::filesystem::create_directories(root / "assets", ec);
            ASSERT_FALSE(ec);

            fs = new NativeFileSystem(FilePath(root / "assets"));
            AssetDataBase::Get()->SetWorkSpaceFs(fs);
            AssetManager::Get()->SetSourceCatalog(AssetDataBase::Get());
            EditorAssetCatalog::Get()->Refresh();

            world  = WorldPtr(World::CreateWorld());
            system = new ParticleSystem();
            world->AddSubSystem(Name("Particle"), system);
            EditorWorldContext::Get()->SetWorld(world.Get(), true);

            provider = std::make_unique<ParticleMcpProvider>();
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
            AssetDataBase::Get()->Reset();
            AssetManager::Get()->SetSourceCatalog(nullptr);
            EditorAssetCatalog::Get()->Refresh();
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }

        std::filesystem::path                root;
        NativeFileSystemPtr                  fs;
        WorldPtr                             world;
        ParticleSystem                      *system = nullptr;
        std::unique_ptr<ParticleMcpProvider> provider;
    };

} // namespace

TEST_F(ParticleMcpFixture, SchemaResourceIsGeneratedFromReflectionWithAllFiveStages)
{
    const auto res = ReadResourceSync("sky://particle/schema");
    ASSERT_TRUE(res.status) << res.status.message;
    rapidjson::Document doc;
    ASSERT_TRUE(ParseJson(res.content, doc));

    ASSERT_TRUE(doc.HasMember("particleAttributes"));
    ASSERT_TRUE(doc["particleAttributes"].HasMember("properties"));
    EXPECT_TRUE(doc["particleAttributes"]["properties"].HasMember("position"));
    EXPECT_TRUE(doc["particleAttributes"]["properties"].HasMember("velocity"));
    EXPECT_TRUE(doc["particleAttributes"]["properties"].HasMember("initialColorPacked"));

    ASSERT_TRUE(doc.HasMember("stages"));
    const auto &stages = doc["stages"];
    EXPECT_EQ(stages["emitterInit"].Size(), 4u);
    EXPECT_EQ(stages["emitterUpdate"].Size(), 4u);
    EXPECT_EQ(stages["particleSpawn"].Size(), 14u);
    EXPECT_EQ(stages["solverUpdate"].Size(), 19u);
    EXPECT_EQ(stages["renderers"].Size(), 3u);
    EXPECT_TRUE(doc.HasMember("subEmitterRule"));
    for (const char *stageKey : {"emitterInit", "emitterUpdate", "particleSpawn", "solverUpdate"}) {
        for (const auto &op : stages[stageKey].GetArray()) {
            ASSERT_TRUE(op.HasMember("opCode") && op["opCode"].IsString());
            EXPECT_GT(op["opCode"].GetStringLength(), 0u);
        }
    }
    EXPECT_EQ(doc["presets"].Size(), static_cast<rapidjson::SizeType>(ParticlePresetKind::END));
    EXPECT_TRUE(doc.HasMember("gpuCapabilities"));
    EXPECT_TRUE(doc.HasMember("limits"));
}

TEST_F(ParticleMcpFixture, MultiEmitterCreateInspectSystemEditStageEditAndInstanceEditWorkflow)
{
    // 1. Create a 2-emitter system with shared UserParameters and spawn an actor in the world.
    const auto createRes = CallToolSync("particle_system_create", R"({
        "path": "Project/particles/campfire.particle",
        "cook": false,
        "spawnActor": true,
        "actorName": "CampfireActor",
        "translation": [1, 2, 3],
        "userParameters": [
            {"name": "wind", "type": "VEC3", "vec3Default": [0.5, 0.0, 0.0]}
        ],
        "emitterPresets": [
            {"name": "flames", "preset": "CAMPFIRE_FLAME", "simTarget": "GPU", "capacity": 128},
            {"name": "sparks", "preset": "SPARKS", "simTarget": "CPU", "capacity": 64}
        ]
    })");
    ASSERT_TRUE(createRes.status) << createRes.status.message;
    rapidjson::Document created;
    ASSERT_TRUE(ParseJson(createRes.contentJson, created));
    ASSERT_EQ(created["emitterCount"].GetUint(), 2u);
    const std::string assetUuid = created["uuid"].GetString();
    const std::string actorUuid = created["actorUuid"].GetString();
    ASSERT_FALSE(assetUuid.empty());
    ASSERT_FALSE(actorUuid.empty());

    // 2. Read hierarchical resources: systems list, system detail, single emitter detail.
    const auto listRes = ReadResourceSync("sky://particle/systems");
    ASSERT_TRUE(listRes.status) << listRes.status.message;
    rapidjson::Document listDoc;
    ASSERT_TRUE(ParseJson(listRes.content, listDoc));
    EXPECT_GE(listDoc["count"].GetUint(), 1u);

    const auto sysRes = ReadResourceSync("sky://particle/system/" + assetUuid);
    ASSERT_TRUE(sysRes.status) << sysRes.status.message;
    rapidjson::Document sysDoc;
    ASSERT_TRUE(ParseJson(sysRes.content, sysDoc));
    EXPECT_EQ(sysDoc["system"]["emitters"].Size(), 2u);

    const auto emRes = ReadResourceSync("sky://particle/system/" + assetUuid + "/emitter/sparks");
    ASSERT_TRUE(emRes.status) << emRes.status.message;
    rapidjson::Document emDoc;
    ASSERT_TRUE(ParseJson(emRes.content, emDoc));
    EXPECT_STREQ(emDoc["emitter"]["name"].GetString(), "sparks");

    // 3. System-level atomic edit: duplicate emitter, toggle state, reorder.
    const auto sysEditRes = CallToolSync("particle_system_edit", R"({
        "assetUuid": ")" + assetUuid + R"(",
        "cook": false,
        "emitterOps": [
            {"op": "duplicate", "source": "sparks", "newName": "embers"},
            {"op": "set_state", "name": "embers", "enabled": true, "capacity": 96, "simTarget": "GPU"},
            {"op": "reorder", "order": ["embers", "flames", "sparks"]}
        ]
    })");
    ASSERT_TRUE(sysEditRes.status) << sysEditRes.status.message;
    rapidjson::Document sysEdited;
    ASSERT_TRUE(ParseJson(sysEditRes.contentJson, sysEdited));
    EXPECT_EQ(sysEdited["emitterCount"].GetUint(), 3u);
    EXPECT_STREQ(sysEdited["compiled"]["emitters"][0]["name"].GetString(), "embers");
    EXPECT_EQ(sysEdited["compiled"]["emitters"][0]["capacity"].GetUint(), 96u);

    // 4. Multi-stage op edit on "embers": add WindForceOp bound to UserParam + patch SpriteRendererConfig.
    const auto stageEditRes = CallToolSync("particle_emitter_edit_stage", R"({
        "assetUuid": ")" + assetUuid + R"(",
        "emitterName": "embers",
        "cook": false,
        "stages": {
            "solverUpdate": [
                {"action": "add", "type": "WindForceOp", "name": "breeze", "params": {"velocity": {"mode": "USER_PARAM", "userParam": "wind"}}}
            ],
            "renderers": [
                {"action": "patch", "index": 0, "params": {"velocityStretch": 0.25, "blend": "ADDITIVE"}}
            ]
        }
    })");
    ASSERT_TRUE(stageEditRes.status) << stageEditRes.status.message;

    // 5. Inspect via tool & verify UserParam binding compiled into dynamicFloat4Count.
    const auto inspectRes =
        CallToolSync("particle_system_inspect", R"({"assetUuid": ")" + assetUuid + R"(", "emitterName": "embers"})");
    ASSERT_TRUE(inspectRes.status) << inspectRes.status.message;
    rapidjson::Document inspected;
    ASSERT_TRUE(ParseJson(inspectRes.contentJson, inspected));
    EXPECT_GE(inspected["summary"]["dynamicFloat4Count"].GetUint(), 1u);

    // 6. Edit scene actor instance via particle_instance_edit (rateScale + budget + cameraOffset + translation + userParamOverrides) with Undo.
    const auto badConflictRes = CallToolSync("particle_instance_edit", R"({"spawnActor": true, "actorUuid": ")" + actorUuid + R"("})");
    EXPECT_FALSE(badConflictRes.status);

    const auto badTypeRes = CallToolSync("particle_system_edit", R"({"assetUuid": ")" + assetUuid +
                                                                     R"(", "emitterOps": [{"op":"set_state","name":"embers","capacity":"bad"}]})");
    EXPECT_FALSE(badTypeRes.status);

    const auto instEditRes = CallToolSync("particle_instance_edit", R"({
        "actorUuid": ")" + actorUuid + R"(",
        "rateScale": 2.0,
        "budget": 64,
        "cameraOffset": [0.0, 8.0, 0.0],
        "translation": [4.0, 5.0, 6.0],
        "userParamOverrides": [
            {"name": "wind", "type": "VEC3", "vec3Value": [3.0, 0.0, 0.0]}
        ]
    })");
    ASSERT_TRUE(instEditRes.status) << instEditRes.status.message;
    auto *actor = world->GetActorByUuid(Uuid::CreateFromString(actorUuid));
    ASSERT_NE(actor, nullptr);
    auto *pc = actor->GetComponent<ParticleComponent>();
    ASSERT_NE(pc, nullptr);
    auto *tc = actor->GetComponent<TransformComponent>();
    ASSERT_NE(tc, nullptr);
    EXPECT_FLOAT_EQ(tc->GetLocalTransform().translation.x, 4.f);
    EXPECT_FLOAT_EQ(tc->GetLocalTransform().translation.y, 5.f);
    EXPECT_FLOAT_EQ(tc->GetLocalTransform().translation.z, 6.f);
    EXPECT_FLOAT_EQ(pc->GetRateScale(), 2.f);
    EXPECT_EQ(pc->GetBudget(), 64u);
    EXPECT_FLOAT_EQ(pc->GetCameraOffset().y, 8.f);
    ASSERT_EQ(pc->GetUserParamOverrides().size(), 1u);
    EXPECT_FLOAT_EQ(pc->GetUserParamOverrides()[0].vec3Value.x, 3.f);

    // 7. Read live runtime telemetry resource.
    world->StartSimulation();
    world->Tick(0.1f);
    const auto rtRes = ReadResourceSync("sky://particle/runtime/world");
    ASSERT_TRUE(rtRes.status) << rtRes.status.message;
    rapidjson::Document rtDoc;
    ASSERT_TRUE(ParseJson(rtRes.content, rtDoc));
    EXPECT_EQ(rtDoc["instanceCount"].GetUint(), 1u);

    // Undo instance edit restores previous values including transform.
    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_FLOAT_EQ(pc->GetRateScale(), 1.f);
    EXPECT_EQ(pc->GetBudget(), 0u);
    EXPECT_FLOAT_EQ(pc->GetCameraOffset().y, 10.f);
    EXPECT_FLOAT_EQ(tc->GetLocalTransform().translation.x, 1.f);
}

TEST_F(ParticleMcpFixture, ProceduralTextureToolGeneratesValidPng)
{
    const auto res = CallToolSync("particle_create_texture", R"({
        "path": "Project/textures/spark_glow.png",
        "preset": "glow",
        "size": 64,
        "cook": false
    })");
    ASSERT_TRUE(res.status) << res.status.message;
    rapidjson::Document doc;
    ASSERT_TRUE(ParseJson(res.contentJson, doc));
    EXPECT_EQ(doc["width"].GetUint(), 64u);
    EXPECT_EQ(doc["height"].GetUint(), 64u);
    EXPECT_GT(doc["byteSize"].GetUint64(), 64u);
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    testing::AddGlobalTestEnvironment(new ParticleMcpTestEnvironment());
    return RUN_ALL_TESTS();
}
