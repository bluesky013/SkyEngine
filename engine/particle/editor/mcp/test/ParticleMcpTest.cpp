#include <gtest/gtest.h>

#include <core/file/FileSystem.h>
#include <editor/core/EditorCore.h>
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
#include <particle/assets/ParticleEffectSource.h>
#include <particle/builder/ParticleEffectBuilder.h>
#include <particle/editor/ParticleMcpProvider.h>
#include <particle/world/ParticleComponent.h>
#include <particle/world/ParticleSystem.h>
#include <particle/world/ParticleWorldConfig.h>
#include <rapidjson/document.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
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

    class ParticleMcpTestEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override
        {
            auto *ctx = SerializationContext::Get();
            RegisterParticleAssets(ctx);
            RegisterParticleWorldConfig(ctx);
            ParticleComponent::Reflect(ctx);
            RegisterParticleBuilder();

            auto &subReg = WorldSubSystemRegistry::Get();
            if (!subReg.IsRegistered(Name("Particle"))) {
                if (const auto *schema = subReg.GetPersistentSchema(Name("Particle"), false); schema != nullptr) {
                    auto registration    = *schema;
                    registration.factory = [](World &, const Any &config) -> std::unique_ptr<IWorldSubSystem> {
                        const auto *value = config.GetAsConst<ParticleWorldConfig>();
                        auto        sys   = std::make_unique<ParticleSystem>();
                        if (!sys->SetConfig(value ? *value : ParticleWorldConfig{})) {
                            return {};
                        }
                        return sys;
                    };
                    subReg.Register(Name("Particle"), std::move(registration));
                }
            }
        }
    };

    class ParticleTestPropertySource final : public IEditorPropertySource {
    public:
        explicit ParticleTestPropertySource(World *w) : world(w) {}

        std::vector<PropertyObject> Resolve(const Uuid &entityId) const override
        {
            std::vector<PropertyObject> out;
            auto                       *actor = world != nullptr ? world->GetActorByUuid(entityId) : nullptr;
            if (actor == nullptr) {
                return out;
            }
            if (auto *pc = actor->GetComponent<ParticleComponent>(); pc != nullptr) {
                const auto *node = GetTypeNode(TypeInfo<ParticleComponentData>::RegisteredId());
                if (node != nullptr) {
                    out.push_back(PropertyObject{const_cast<ParticleComponentData *>(&pc->GetData()), node, "ParticleComponent", {},
                                                 MakeComponentTypeId("ParticleComponent")});
                }
            }
            return out;
        }

        bool CanEditProperty(const Uuid &entityId, const PropertyDescriptor &property) const override
        {
            auto *actor = world != nullptr ? world->GetActorByUuid(entityId) : nullptr;
            return actor != nullptr && property.IsValid() && property.GetOwnerTypeId() == MakeComponentTypeId("ParticleComponent");
        }

        UndoCommandPtr MakeEditCommand(const Uuid &entityId, const PropertyDescriptor &property, Any value) override
        {
            class EditFieldCmd final : public UndoCommand {
            public:
                EditFieldCmd(World *w, Uuid id, std::string field, Any beforeVal, Any afterVal)
                    : UndoCommand("test set field"), world(w), entityId(id), fieldName(std::move(field)), before(std::move(beforeVal)), after(std::move(afterVal))
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool TryDo() override { return Apply(after); }
                bool TryUndo() override { return Apply(before); }

            private:
                bool Apply(const Any &v)
                {
                    auto *actor = world != nullptr ? world->GetActorByUuid(entityId) : nullptr;
                    auto *comp  = actor != nullptr ? actor->GetComponent<ParticleComponent>() : nullptr;
                    if (comp == nullptr) {
                        return false;
                    }
                    std::string err;
                    return comp->SetPersistentField(fieldName, v, &err);
                }

                World      *world;
                Uuid        entityId;
                std::string fieldName;
                Any         before;
                Any         after;
            };
            Any prev = property.GetValue();
            return std::make_unique<EditFieldCmd>(world, entityId, property.GetName(), std::move(prev), std::move(value));
        }

        World *world = nullptr;
    };

    class ParticleTestSceneDocument final : public SceneDocument {
    public:
        explicit ParticleTestSceneDocument(WorldPtr w) : SceneDocument("test-scene"), world(std::move(w)), props(world.Get()) {}

        bool               Save() override { return true; }
        bool               Load() override { return true; }
        World             *GetWorld() const override { return world.Get(); }
        WorldPtr           CreatePlayWorld() override { return {}; }
        const std::string &GetLastError() const override { return lastError; }
        bool               IsReadOnly() const override { return readOnly; }
        bool   AllowsDirectWorldEditing() const override { return false; }
        bool   SupportsStructureCommands() const override { return true; }
        IEditorPropertySource *GetPropertySource() override { return &props; }
        uint64_t               GetEditRevision() const override { return revision; }

        bool CanStructure(const SceneStructureRequest &req) const override
        {
            return !readOnly && req.operation == SceneStructureOperation::CREATE;
        }
        UndoCommandPtr MakeStructureCommand(const SceneStructureRequest &req) override
        {
            class CreateCmd final : public UndoCommand {
            public:
                CreateCmd(World *w, Uuid id, std::string name, uint64_t &rev)
                    : UndoCommand("create actor"), world(w), actorId(id), actorName(std::move(name)), revision(rev)
                {
                }
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool TryDo() override
                {
                    if (!detached) {
                        detached = std::make_unique<Actor>(actorId);
                        detached->SetName(actorName);
                        detached->AddComponent<TransformComponent>();
                    }
                    const bool ok = world->TryAttachToWorld(detached) != nullptr;
                    if (ok) {
                        ++revision;
                    }
                    return ok;
                }
                bool TryUndo() override
                {
                    auto *actor = world->GetActorByUuid(actorId);
                    if (actor == nullptr) {
                        return false;
                    }
                    detached = world->DetachFromWorld(actor);
                    if (detached != nullptr) {
                        ++revision;
                        return true;
                    }
                    return false;
                }

                World                 *world;
                Uuid                   actorId;
                std::string            actorName;
                uint64_t              &revision;
                std::unique_ptr<Actor> detached;
            };
            return std::make_unique<CreateCmd>(world.Get(), req.createdEntity, req.name, revision);
        }

        bool ReadTransform(const Uuid &entity, SceneTransformState &out) const override
        {
            auto *actor = world->GetActorByUuid(entity);
            auto *tr    = actor != nullptr ? actor->GetComponent<TransformComponent>() : nullptr;
            if (tr == nullptr) {
                return false;
            }
            out.entity = entity;
            out.local  = tr->GetLocalTransform();
            return true;
        }
        UndoCommandPtr MakeTransformCommand(const SceneTransformState &before, const Transform &after) override
        {
            class TrCmd final : public UndoCommand {
            public:
                TrCmd(World *w, Uuid id, Transform b, Transform a) : UndoCommand("tr"), world(w), entity(id), beforeTr(b), afterTr(a) {}
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool TryDo() override { return Set(afterTr); }
                bool TryUndo() override { return Set(beforeTr); }
                bool Set(const Transform &t)
                {
                    auto *actor = world->GetActorByUuid(entity);
                    auto *tr    = actor != nullptr ? actor->GetComponent<TransformComponent>() : nullptr;
                    if (tr == nullptr) {
                        return false;
                    }
                    tr->SetLocalTransform(t);
                    return true;
                }
                World    *world;
                Uuid      entity;
                Transform beforeTr;
                Transform afterTr;
            };
            return std::make_unique<TrCmd>(world.Get(), before.entity, before.local, after);
        }

        bool CanComponent(const SceneComponentRequest &req) const override
        {
            return !readOnly && req.operation == SceneComponentOperation::ADD;
        }
        UndoCommandPtr MakeComponentCommand(const SceneComponentRequest &req) override
        {
            class CompCmd final : public UndoCommand {
            public:
                CompCmd(World *w, Uuid e, Uuid ct, uint64_t &rev) : UndoCommand("add comp"), world(w), entity(e), compType(ct), revision(rev) {}
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool TryDo() override
                {
                    auto *actor = world->GetActorByUuid(entity);
                    if (actor == nullptr || actor->HasComponent(compType)) {
                        return false;
                    }
                    if (!detached) {
                        detached = ComponentFactory::Get()->Create(compType);
                    }
                    const bool ok = detached != nullptr && actor->AttachComponent(detached);
                    if (ok) {
                        ++revision;
                    }
                    return ok;
                }
                bool TryUndo() override
                {
                    auto *actor = world->GetActorByUuid(entity);
                    if (actor == nullptr) {
                        return false;
                    }
                    detached = actor->DetachComponent(compType);
                    if (detached != nullptr) {
                        ++revision;
                        return true;
                    }
                    return false;
                }
                World              *world;
                Uuid                entity;
                Uuid                compType;
                uint64_t           &revision;
                Actor::ComponentPtr detached;
            };
            return std::make_unique<CompCmd>(world.Get(), req.entity, req.componentType, revision);
        }

        bool IsSubSystemEnabled(const std::string &name, bool &enabled) const override
        {
            if (name != "Particle") {
                return false;
            }
            enabled = particleSubEnabled;
            return true;
        }
        UndoCommandPtr MakeSubSystemEnabledCommand(const std::string &name, bool enabled) override
        {
            class SubCmd final : public UndoCommand {
            public:
                SubCmd(bool &flag, bool next) : UndoCommand("sub"), target(flag), before(flag), after(next) {}
                void Do() override { (void)TryDo(); }
                void Undo() override { (void)TryUndo(); }
                bool TryDo() override
                {
                    target = after;
                    return true;
                }
                bool TryUndo() override
                {
                    target = before;
                    return true;
                }
                bool &target;
                bool  before;
                bool  after;
            };
            return name == "Particle" ? std::make_unique<SubCmd>(particleSubEnabled, enabled) : nullptr;
        }

        WorldPtr                   world;
        ParticleTestPropertySource props;
        std::string                lastError;
        bool                       readOnly           = false;
        bool                       particleSubEnabled = false;
        uint64_t                   revision           = 1;
    };

} // namespace

TEST(ParticleMcpTest, SchemaResourceExposesSupportedModulesAndPresets)
{
    auto *reg = McpRegistry::Get();
    ASSERT_NE(reg, nullptr);
    reg->Clear();

    ParticleMcpProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    const auto res = ReadResourceSync("sky://particle/schema");
    ASSERT_TRUE(res.status.Ok()) << res.status.message;
    rapidjson::Document doc;
    ASSERT_TRUE(ParseJson(res.content, doc));
    EXPECT_STREQ(doc["sourceExtension"].GetString(), ".particle");
    ASSERT_TRUE(doc["modules"].IsArray());
    EXPECT_EQ(doc["modules"].Size(), 10u);
    ASSERT_TRUE(doc["texturePresets"].IsArray());
    EXPECT_EQ(doc["texturePresets"].Size(), 6u);

    // Verify INITIALIZE schema exposes velocitySpread, positionSpread, angularVelocity.
    bool foundVelocitySpread = false;
    bool foundAngularVel     = false;
    for (const auto &m : doc["modules"].GetArray()) {
        if (std::string_view(m["type"].GetString()) == "INITIALIZE") {
            for (const auto &p : m["parameters"].GetArray()) {
                const std::string_view pName(p["name"].GetString());
                if (pName == "velocitySpread") {
                    foundVelocitySpread = true;
                }
                if (pName == "angularVelocity") {
                    foundAngularVel = true;
                }
            }
        }
    }
    EXPECT_TRUE(foundVelocitySpread);
    EXPECT_TRUE(foundAngularVel);

    provider.Unregister(*reg);
}

TEST(ParticleMcpTest, EndToEndCreateTextureCreateEffectEditInspectAndSceneUndo)
{
    const auto tempRoot = std::filesystem::temp_directory_path() / ("sky_particle_mcp_test_" + Uuid::Create().ToString());
    std::filesystem::create_directories(tempRoot / "workspace");

    auto *db            = AssetDataBase::Get();
    const auto prevWs   = db->GetWorkSpaceFs();
    NativeFileSystemPtr wsFs = new NativeFileSystem(FilePath((tempRoot / "workspace").string()));
    db->SetWorkSpaceFs(wsFs);
    EditorAssetCatalog::Get()->Refresh();

    WorldPtr world(World::CreateWorld());
    world->Init();
    ParticleTestSceneDocument sceneDoc(world);
    EditorHostServices        services;
    services.getSceneDocument = [&]() -> SceneDocument * { return &sceneDoc; };
    EditorHostServiceRegistry::Get()->BindServices(services);
    EditorWorldContext::Get()->SetWorld(world.Get(), true);
    EditorCore::GetCommandService().Clear();

    auto *reg = McpRegistry::Get();
    reg->Clear();
    ParticleMcpProvider provider;
    ASSERT_TRUE(provider.Register(*reg));

    // 1. Procedurally generate a soft smoke PNG sprite texture (2x2 SubUV atlas).
    const auto texRes = CallToolSync(
        "particle_create_texture",
        R"({"path":"Project/Textures/smoke_atlas","preset":"smoke_puff","size":64,"subUvCols":2,"subUvRows":2,"cook":false})");
    ASSERT_TRUE(texRes.status.Ok()) << texRes.status.message;
    rapidjson::Document texDoc;
    ASSERT_TRUE(ParseJson(texRes.contentJson, texDoc));
    const std::string texUuid = texDoc["uuid"].GetString();
    EXPECT_FALSE(texUuid.empty());
    EXPECT_EQ(texDoc["width"].GetUint(), 64u);
    EXPECT_EQ(texDoc["height"].GetUint(), 64u);
    EXPECT_GT(texDoc["byteSize"].GetUint64(), 64u);

    // Verify valid PNG magic header on disk.
    const auto pngFile = tempRoot / "workspace" / "Textures" / "smoke_atlas.png";
    ASSERT_TRUE(std::filesystem::exists(pngFile));
    std::ifstream pngIn(pngFile, std::ios::binary);
    uint8_t       magic[8]{};
    pngIn.read(reinterpret_cast<char *>(magic), 8);
    EXPECT_EQ(magic[0], 0x89);
    EXPECT_EQ(magic[1], 'P');
    EXPECT_EQ(magic[2], 'N');
    EXPECT_EQ(magic[3], 'G');

    // Reject invalid texture preset and size.
    EXPECT_EQ(CallToolSync("particle_create_texture", R"({"path":"Project/Textures/bad","preset":"nope","cook":false})").status.code,
              McpErrorCode::INVALID_REQUEST);
    EXPECT_EQ(CallToolSync("particle_create_texture", R"({"path":"Project/Textures/bad","size":1024,"cook":false})").status.code,
              McpErrorCode::INVALID_REQUEST);

    // 2. Create a .particle effect referencing the generated PNG texture, spawn actor, auto-enable Particle subsystem.
    const std::string createArgs =
        std::string(R"({"path":"Project/Effects/campfire","cook":false,"spawnActor":true,"actorName":"CampfireFX","translation":[1,0.5,-2],"rateScale":1.25,"effect":{"version":1,"fixedBounds":{"min":[-4,-1,-4],"max":[4,6,4]},"emitters":[{"name":"flame","simTarget":"CPU","space":"WORLD","capacity":256,"spawn":{"rate":45,"warmupSeconds":0.5},"modules":[{"type":"INITIALIZE","params":{"lifetime":{"min":0.5,"max":1.1},"size":{"min":0.25,"max":0.45},"angularVelocity":{"min":-1.5,"max":1.5},"positionSpread":[0.2,0.05,0.2],"velocity":[0,2.2,0],"velocitySpread":[0.4,0.3,0.4]}},{"type":"COLOR_OVER_LIFE","params":{"color":[{"time":0,"color":[1,0.9,0.4,1]},{"time":1,"color":[1,0.2,0,0]}]}}],"renderers":[{"type":"SPRITE","blend":"ADDITIVE","texture":")") +
        texUuid + R"("}]}]}})";
    const auto createRes = CallToolSync("particle_create", createArgs);
    ASSERT_TRUE(createRes.status.Ok()) << createRes.status.message;
    rapidjson::Document createDoc;
    ASSERT_TRUE(ParseJson(createRes.contentJson, createDoc));
    const std::string effectUuid = createDoc["uuid"].GetString();
    const std::string actorUuid  = createDoc["actorUuid"].GetString();
    EXPECT_EQ(createDoc["emitterCount"].GetUint64(), 1u);
    EXPECT_EQ(createDoc["totalCapacity"].GetUint64(), 256u);
    EXPECT_TRUE(createDoc["particleSubSystemEnabled"].GetBool());
    EXPECT_TRUE(sceneDoc.particleSubEnabled);

    // Verify spawned actor has TransformComponent + ParticleComponent with effect UUID and rateScale.
    auto *spawned = world->GetActorByUuid(Uuid::CreateFromString(actorUuid));
    ASSERT_NE(spawned, nullptr);
    auto *pc = spawned->GetComponent<ParticleComponent>();
    ASSERT_NE(pc, nullptr);
    EXPECT_EQ(pc->GetData().effect.ToString(), effectUuid);
    EXPECT_FLOAT_EQ(pc->GetData().rateScale, 1.25f);
    auto *tr = spawned->GetComponent<TransformComponent>();
    ASSERT_NE(tr, nullptr);
    EXPECT_FLOAT_EQ(tr->GetLocalTransform().translation.x, 1.0f);
    EXPECT_FLOAT_EQ(tr->GetLocalTransform().translation.z, -2.0f);

    // 3. Undo removes the spawned actor and reverts Particle subsystem flag cleanly.
    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_EQ(world->GetActorByUuid(Uuid::CreateFromString(actorUuid)), nullptr);
    EXPECT_FALSE(sceneDoc.particleSubEnabled);
    ASSERT_TRUE(EditorCore::GetCommandService().Redo());
    EXPECT_NE(world->GetActorByUuid(Uuid::CreateFromString(actorUuid)), nullptr);
    EXPECT_TRUE(sceneDoc.particleSubEnabled);

    // 4. particle_inspect returns valid canonical summary.
    const auto inspectRes = CallToolSync("particle_inspect", std::string(R"({"assetUuid":")") + effectUuid + R"("})");
    ASSERT_TRUE(inspectRes.status.Ok()) << inspectRes.status.message;
    rapidjson::Document inspectDoc;
    ASSERT_TRUE(ParseJson(inspectRes.contentJson, inspectDoc));
    EXPECT_TRUE(inspectDoc["valid"].GetBool());
    EXPECT_EQ(inspectDoc["emitterCount"].GetUint64(), 1u);

    // 5. particle_edit upserts a second emitter (with radial shell + velocityStretch) while preserving exact asset UUID.
    const auto editRes = CallToolSync(
        "particle_edit",
        std::string(R"({"assetUuid":")") + effectUuid +
            R"(","cook":false,"patch":{"upsertEmitters":[{"name":"sparks","simTarget":"CPU","space":"WORLD","capacity":128,"spawn":{"rate":25},"modules":[{"type":"INITIALIZE","params":{"lifetime":{"min":0.4,"max":0.9},"size":0.08,"radialRadius":{"min":0.1,"max":0.3},"radialSpeed":{"min":4.0,"max":8.0}}},{"type":"GRAVITY","params":{"gravity":[0,-4.5,0]}}],"renderers":[{"type":"SPRITE","blend":"ADDITIVE","velocityStretch":0.14}]}]}})");
    ASSERT_TRUE(editRes.status.Ok()) << editRes.status.message;
    rapidjson::Document editDoc;
    ASSERT_TRUE(ParseJson(editRes.contentJson, editDoc));
    EXPECT_STREQ(editDoc["uuid"].GetString(), effectUuid.c_str());
    EXPECT_EQ(editDoc["emitterCount"].GetUint64(), 2u);
    EXPECT_EQ(editDoc["totalCapacity"].GetUint64(), 384u);

    // Non-.particle asset and invalid boolean argument types are rejected as INVALID_REQUEST.
    EXPECT_EQ(CallToolSync("particle_inspect", std::string(R"({"assetUuid":")") + texUuid + R"("})").status.code,
              McpErrorCode::INVALID_REQUEST);
    EXPECT_EQ(CallToolSync("particle_edit", std::string(R"({"assetUuid":")") + texUuid + R"(","cook":false,"patch":{}})").status.code,
              McpErrorCode::INVALID_REQUEST);
    EXPECT_EQ(CallToolSync("particle_edit", std::string(R"({"assetUuid":")") + effectUuid + R"(","cook":"no","patch":{}})").status.code,
              McpErrorCode::INVALID_REQUEST);

    // 6. Reject GPU simTarget and over-budget capacity BEFORE touching disk.
    const auto gpuRes = CallToolSync(
        "particle_create",
        R"({"path":"Project/Effects/bad_gpu","cook":false,"effect":{"version":1,"emitters":[{"name":"e","simTarget":"GPU","capacity":64,"spawn":{"rate":10},"renderers":[{"type":"SPRITE","blend":"ALPHA"}]}]}})");
    EXPECT_EQ(gpuRes.status.code, McpErrorCode::INVALID_REQUEST);
    EXPECT_FALSE(std::filesystem::exists(tempRoot / "workspace" / "Effects" / "bad_gpu.particle"));

    const auto overCapRes = CallToolSync(
        "particle_create",
        R"({"path":"Project/Effects/over_cap","cook":false,"effect":{"version":1,"emitters":[{"name":"e","simTarget":"CPU","capacity":200000,"spawn":{"rate":10},"renderers":[{"type":"SPRITE","blend":"ALPHA"}]}]}})");
    EXPECT_EQ(overCapRes.status.code, McpErrorCode::INVALID_REQUEST);
    EXPECT_FALSE(std::filesystem::exists(tempRoot / "workspace" / "Effects" / "over_cap.particle"));

    // 7. Read-only SceneDocument rejects spawnActor BEFORE writing file (no orphan asset).
    sceneDoc.readOnly = true;
    const auto roRes  = CallToolSync(
        "particle_create",
        R"({"path":"Project/Effects/orphan","cook":false,"spawnActor":true,"effect":{"version":1,"emitters":[{"name":"e","simTarget":"CPU","capacity":32,"spawn":{"rate":5},"renderers":[{"type":"SPRITE","blend":"ALPHA"}]}]}})");
    EXPECT_EQ(roRes.status.code, McpErrorCode::CONFLICT_STATE);
    EXPECT_FALSE(std::filesystem::exists(tempRoot / "workspace" / "Effects" / "orphan.particle"));

    provider.Unregister(*reg);
    EditorCore::GetCommandService().Clear();
    EditorWorldContext::Get()->Clear();
    EditorHostServiceRegistry::Get()->ClearServices();
    db->SetWorkSpaceFs(prevWs);
    EditorAssetCatalog::Get()->Refresh();
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
}

int main(int argc, char *argv[])
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new ParticleMcpTestEnvironment());
    return RUN_ALL_TESTS();
}
