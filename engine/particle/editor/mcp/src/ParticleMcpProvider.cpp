#include <particle/editor/ParticleMcpProvider.h>

#include "ParticleProceduralTexture.h"

#include <core/logger/Logger.h>
#include <core/math/Quaternion.h>
#include <core/math/Vector3.h>
#include <core/util/Uuid.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/AssetCookService.h>
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/extension/EditorHostServices.h>
#include <editor/core/play/PlaySession.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/world/Actor.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <mcp/McpRegistry.h>
#include <particle/ParticleProgram.h>
#include <particle/ParticleSchema.h>
#include <particle/assets/ParticleEffectSource.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

static const char *AUDIT_TAG = "McpAudit";

namespace sky::particle::editor {
namespace {

    using sky::mcp::McpContinuation;
    using sky::mcp::McpErrorCode;
    using sky::mcp::McpPermissionTier;
    using sky::mcp::McpRegistry;
    using sky::mcp::McpResourceDesc;
    using sky::mcp::McpResourceReadRequest;
    using sky::mcp::McpResourceResult;
    using sky::mcp::McpStatus;
    using sky::mcp::McpToolDesc;
    using sky::mcp::McpToolInvocation;
    using sky::mcp::McpToolResult;

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

    constexpr uint32_t kMaxInteractiveTotalCapacity = 100000u;

    std::string ToJson(const JsonValue &val)
    {
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        val.Accept(writer);
        return std::string(buf.GetString(), buf.GetSize());
    }

    void AddStr(JsonValue &obj, const char *key, std::string_view val, JsonAlloc &alloc)
    {
        JsonValue k(key, alloc);
        JsonValue v(val.data(), static_cast<rapidjson::SizeType>(val.size()), alloc);
        obj.AddMember(k, v, alloc);
    }

    bool ParseObjectArgs(std::string_view json, rapidjson::Document &doc)
    {
        if (json.empty()) {
            doc.SetObject();
            return true;
        }
        doc.Parse(json.data(), json.size());
        return !doc.HasParseError() && doc.IsObject();
    }

    bool EndsWithCaseInsensitive(std::string_view text, std::string_view suffix)
    {
        if (text.size() < suffix.size()) {
            return false;
        }
        const size_t offset = text.size() - suffix.size();
        for (size_t i = 0; i < suffix.size(); ++i) {
            const auto a = static_cast<unsigned char>(text[offset + i]);
            const auto b = static_cast<unsigned char>(suffix[i]);
            if (std::tolower(a) != std::tolower(b)) {
                return false;
            }
        }
        return true;
    }

    bool TryParseVec3Array(const JsonValue &val, Vector3 &out)
    {
        if (!val.IsArray() || val.Size() != 3u) {
            return false;
        }
        for (uint32_t i = 0; i < 3u; ++i) {
            if (!val[i].IsNumber() || !std::isfinite(val[i].GetDouble())) {
                return false;
            }
        }
        out = Vector3{static_cast<float>(val[0].GetDouble()), static_cast<float>(val[1].GetDouble()),
                      static_cast<float>(val[2].GetDouble())};
        return true;
    }

    bool ParseOptionalBool(const JsonValue &args, const char *key, bool defaultVal, bool &outVal)
    {
        outVal = defaultVal;
        if (!args.HasMember(key)) {
            return true;
        }
        if (!args[key].IsBool()) {
            return false;
        }
        outVal = args[key].GetBool();
        return true;
    }

    std::string_view CookStateToString(sky::editor::AssetCookState state)
    {
        switch (state) {
        case sky::editor::AssetCookState::NotCooked: return "NotCooked";
        case sky::editor::AssetCookState::Cooking:   return "Cooking";
        case sky::editor::AssetCookState::Ready:     return "Ready";
        case sky::editor::AssetCookState::Failed:    return "Failed";
        default:                                     return "Unknown";
        }
    }

    std::string_view SimSpaceToString(ParticleSimSpace space)
    {
        switch (space) {
        case ParticleSimSpace::WORLD:  return "WORLD";
        case ParticleSimSpace::LOCAL:  return "LOCAL";
        case ParticleSimSpace::CUSTOM: return "CUSTOM";
        default:                       return "UNKNOWN";
        }
    }

    std::string_view BlendModeToString(ParticleBlendMode blend)
    {
        switch (blend) {
        case ParticleBlendMode::ADDITIVE:      return "ADDITIVE";
        case ParticleBlendMode::ALPHA:         return "ALPHA";
        case ParticleBlendMode::PREMULTIPLIED: return "PREMULTIPLIED";
        default:                               return "UNKNOWN";
        }
    }

    std::string_view ParamShapeToString(ParticleParameterShape shape)
    {
        switch (shape) {
        case ParticleParameterShape::SCALAR:   return "SCALAR";
        case ParticleParameterShape::VECTOR:   return "VECTOR";
        case ParticleParameterShape::GRADIENT: return "GRADIENT";
        default:                               return "UNKNOWN";
        }
    }

    uint64_t ComputeTotalCapacity(const ParticleEffectDesc &effect)
    {
        uint64_t total = 0;
        for (const auto &emitter : effect.emitters) {
            total += emitter.capacity;
        }
        return total;
    }

    McpStatus ValidateAndCompileParticleEffect(const ParticleEffectDesc &effect, ParticleCompileResult &outCompiled)
    {
        outCompiled = CompileParticleEffect(effect);
        if (!outCompiled.succeeded) {
            std::string msg = "particle effect compilation failed";
            if (!outCompiled.diagnostics.empty()) {
                msg = "emitter[" + std::to_string(outCompiled.diagnostics.front().emitter) +
                      "]: " + outCompiled.diagnostics.front().message;
            }
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, msg);
        }
        const uint64_t totalCap = ComputeTotalCapacity(effect);
        if (totalCap > kMaxInteractiveTotalCapacity) {
            return McpStatus::Error(
                McpErrorCode::INVALID_REQUEST,
                "total particle capacity (" + std::to_string(totalCap) + ") exceeds interactive budget (" +
                    std::to_string(kMaxInteractiveTotalCapacity) + ")");
        }
        return McpStatus::Success();
    }

    JsonValue BuildDiagnosticsJson(const ParticleCompileResult &compiled, JsonAlloc &alloc)
    {
        JsonValue arr(rapidjson::kArrayType);
        for (const auto &diag : compiled.diagnostics) {
            JsonValue obj(rapidjson::kObjectType);
            obj.AddMember("emitter", diag.emitter, alloc);
            AddStr(obj, "message", diag.message, alloc);
            arr.PushBack(obj, alloc);
        }
        return arr;
    }

    JsonValue BuildEmitterSummaryJson(const ParticleEffectDesc &effect, JsonAlloc &alloc)
    {
        JsonValue arr(rapidjson::kArrayType);
        for (const auto &emitter : effect.emitters) {
            JsonValue obj(rapidjson::kObjectType);
            AddStr(obj, "name", emitter.name.GetStr(), alloc);
            obj.AddMember("capacity", emitter.capacity, alloc);
            AddStr(obj, "space", SimSpaceToString(emitter.space), alloc);
            obj.AddMember("spawnRate", static_cast<double>(emitter.spawn.rate), alloc);
            obj.AddMember("burstCount", emitter.spawn.burstCount, alloc);
            obj.AddMember("burstInterval", static_cast<double>(emitter.spawn.burstInterval), alloc);
            obj.AddMember("warmupSeconds", static_cast<double>(emitter.spawn.warmupSeconds), alloc);
            obj.AddMember("moduleCount", static_cast<uint64_t>(emitter.modules.size()), alloc);
            JsonValue blends(rapidjson::kArrayType);
            JsonValue textures(rapidjson::kArrayType);
            for (const auto &r : emitter.renderers) {
                const auto b = BlendModeToString(r.blend);
                blends.PushBack(JsonValue(b.data(), static_cast<rapidjson::SizeType>(b.size()), alloc), alloc);
                if (static_cast<bool>(r.texture)) {
                    const std::string id = r.texture.ToString();
                    textures.PushBack(JsonValue(id.c_str(), static_cast<rapidjson::SizeType>(id.size()), alloc), alloc);
                }
            }
            obj.AddMember("blendModes", blends, alloc);
            obj.AddMember("textures", textures, alloc);
            arr.PushBack(obj, alloc);
        }
        return arr;
    }

    McpStatus ResolveCatalogAsset(const JsonValue &args, sky::editor::EditorAssetItem &outItem)
    {
        auto *catalog = sky::editor::EditorAssetCatalog::Get();
        if (catalog == nullptr) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "EditorAssetCatalog unavailable");
        }
        if (args.HasMember("assetUuid") && args["assetUuid"].IsString() && args["assetUuid"].GetStringLength() > 0) {
            const Uuid id = Uuid::CreateFromString(args["assetUuid"].GetString());
            if (!static_cast<bool>(id)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'assetUuid'");
            }
            if (!catalog->Find(id, outItem)) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND, "particle asset not found for uuid");
            }
        } else if (args.HasMember("path") && args["path"].IsString() && args["path"].GetStringLength() > 0) {
            if (!catalog->FindByPath(args["path"].GetString(), outItem)) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND,
                                        std::string("particle asset not found at path: ") + args["path"].GetString());
            }
        } else {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected 'assetUuid' or 'path'");
        }
        if (!EndsWithCaseInsensitive(outItem.path, ".particle") && outItem.type != "ParticleEffect") {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "asset is not a .particle effect: " + outItem.path);
        }
        return McpStatus::Success();
    }

    McpStatus ReadSourceTextByUuid(const Uuid &uuid, std::string &outText)
    {
        auto *db = AssetDataBase::Get();
        if (db == nullptr) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetDataBase unavailable");
        }
        std::string absPath;
        if (!db->GetAbsoluteSourcePath(uuid, absPath) || absPath.empty()) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "source file path unavailable for asset");
        }
        std::ifstream ifs(absPath, std::ios::binary);
        if (!ifs) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "failed to open source file: " + absPath);
        }
        outText.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
        if (outText.empty() || outText.size() > MAX_PARTICLE_SOURCE_BYTES) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "particle source file is empty or exceeds size limit");
        }
        return McpStatus::Success();
    }

    McpStatus CheckWritableDisplayPath(const std::string &displayPath, bool overwrite, Uuid &outExpectedOwner)
    {
        outExpectedOwner = {};
        if (auto *catalog = sky::editor::EditorAssetCatalog::Get(); catalog != nullptr) {
            sky::editor::EditorAssetItem existing;
            if (catalog->FindByPath(displayPath, existing)) {
                if (!existing.writable) {
                    return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "target mount is read-only: " + displayPath);
                }
                if (!overwrite) {
                    return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "asset already exists and overwrite=false: " + displayPath);
                }
                outExpectedOwner = existing.uuid;
            }
        }
        return McpStatus::Success();
    }

    // ---- SceneDocument-first editable scene helpers (symmetric with AuroraMcpProvider) ----

    struct EditableSceneContext {
        sky::editor::EditorHostServices services;
        sky::editor::SceneDocument     *document = nullptr;
        World                          *world    = nullptr;

        bool UsesSceneDocumentCommands() const
        {
            return document != nullptr && !document->AllowsDirectWorldEditing();
        }
        World *CurrentWorld() const
        {
            if (document != nullptr) {
                return document->GetWorld();
            }
            const auto *worldCtx = sky::editor::EditorWorldContext::Get();
            return worldCtx != nullptr ? worldCtx->GetWorld() : world;
        }
    };

    McpStatus RequireEditableScene(EditableSceneContext &ctx)
    {
        ctx.services = sky::editor::EditorHostServiceRegistry::Get()->GetServices();
        if (ctx.services.playSession != nullptr && ctx.services.playSession->GetState() != sky::editor::PlayState::Editing) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "cannot modify scene while Play-In-Editor is active");
        }
        if (ctx.services.getSceneDocument) {
            ctx.document = ctx.services.getSceneDocument();
        }
        if (ctx.document != nullptr) {
            if (ctx.document->IsReadOnly()) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        ctx.document->GetLastError().empty() ? "active scene document is read-only"
                                                                             : ctx.document->GetLastError());
            }
            ctx.world = ctx.document->GetWorld();
            if (ctx.world == nullptr) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "active scene document has no world");
            }
            return McpStatus::Success();
        }
        const auto *worldCtx = sky::editor::EditorWorldContext::Get();
        if (worldCtx == nullptr || worldCtx->GetWorld() == nullptr) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "no active editor world");
        }
        if (!worldCtx->IsEditable()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "active editor world is read-only");
        }
        ctx.world = worldCtx->GetWorld();
        return McpStatus::Success();
    }

    World *ResolveBoundEditableWorld(const Uuid &expectedRuntimeId)
    {
        const auto services = sky::editor::EditorHostServiceRegistry::Get()->GetServices();
        if (services.playSession != nullptr && services.playSession->GetState() != sky::editor::PlayState::Editing) {
            return nullptr;
        }
        const auto *worldCtx = sky::editor::EditorWorldContext::Get();
        if (worldCtx == nullptr || !worldCtx->IsEditable() || worldCtx->GetWorld() == nullptr) {
            return nullptr;
        }
        World *world = worldCtx->GetWorld();
        return world->GetRuntimeId() == expectedRuntimeId ? world : nullptr;
    }

    class PreExecutedBatchCommand final : public sky::editor::UndoCommand {
    public:
        PreExecutedBatchCommand(std::string label, std::vector<sky::editor::UndoCommandPtr> cmds)
            : UndoCommand(std::move(label)), children(std::move(cmds))
        {
        }
        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }
        bool TryDo() override
        {
            if (firstDo) {
                firstDo = false;
                return true;
            }
            size_t done = 0;
            for (; done < children.size(); ++done) {
                if (!children[done] || !children[done]->TryDo()) {
                    for (size_t k = done; k > 0; --k) {
                        (void)children[k - 1]->TryUndo();
                    }
                    return false;
                }
            }
            return true;
        }
        bool TryUndo() override
        {
            bool allOk = true;
            for (size_t i = children.size(); i > 0; --i) {
                if (!children[i - 1] || !children[i - 1]->TryUndo()) {
                    allOk = false;
                }
            }
            return allOk;
        }

    private:
        std::vector<sky::editor::UndoCommandPtr> children;
        bool                                     firstDo = true;
    };

    void RollbackCommands(std::vector<sky::editor::UndoCommandPtr> &executed)
    {
        for (size_t i = executed.size(); i > 0; --i) {
            if (executed[i - 1]) {
                (void)executed[i - 1]->TryUndo();
            }
        }
        executed.clear();
    }

    class DirectSpawnActorCommand final : public sky::editor::UndoCommand {
    public:
        DirectSpawnActorCommand(Uuid inWorldId, std::unique_ptr<Actor> inActor, Uuid inParentUuid)
            : UndoCommand("MCP: particle_create (spawn)")
            , worldRuntimeId(inWorldId)
            , actorUuid(inActor != nullptr ? inActor->GetUuid() : Uuid{})
            , parentUuid(inParentUuid)
            , detachedActor(std::move(inActor))
        {
        }
        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }
        bool TryDo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            if (world == nullptr || detachedActor == nullptr) {
                return false;
            }
            Actor *attached = world->TryAttachToWorld(detachedActor);
            if (attached == nullptr) {
                return false;
            }
            if (static_cast<bool>(parentUuid)) {
                if (auto *parent = world->GetActorByUuid(parentUuid); parent != nullptr) {
                    if (auto *trans = attached->GetComponent<TransformComponent>(); trans != nullptr) {
                        const Transform local = trans->GetLocalTransform();
                        attached->SetParent(parent);
                        trans->SetLocalTransform(local);
                    } else {
                        attached->SetParent(parent);
                    }
                }
            }
            return true;
        }
        bool TryUndo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr) {
                return false;
            }
            detachedActor = world->DetachFromWorld(actor);
            return detachedActor != nullptr;
        }

    private:
        Uuid                   worldRuntimeId;
        Uuid                   actorUuid;
        Uuid                   parentUuid;
        std::unique_ptr<Actor> detachedActor;
    };

    class DirectAttachComponentCommand final : public sky::editor::UndoCommand {
    public:
        DirectAttachComponentCommand(Uuid inWorldId, Uuid inActorId, Uuid inCompTypeId)
            : UndoCommand("MCP: attach ParticleComponent")
            , worldRuntimeId(inWorldId)
            , actorUuid(inActorId)
            , compTypeId(inCompTypeId)
        {
        }
        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }
        bool TryDo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr || actor->HasComponent(compTypeId)) {
                return false;
            }
            if (detached == nullptr) {
                detached = ComponentFactory::Get()->Create(compTypeId);
                if (detached == nullptr) {
                    return false;
                }
            }
            return actor->AttachComponent(detached);
        }
        bool TryUndo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr) {
                return false;
            }
            detached = actor->DetachComponent(compTypeId);
            return detached != nullptr;
        }

    private:
        Uuid                worldRuntimeId;
        Uuid                actorUuid;
        Uuid                compTypeId;
        Actor::ComponentPtr detached;
    };

    class DirectSetPersistentFieldCommand final : public sky::editor::UndoCommand {
    public:
        DirectSetPersistentFieldCommand(Uuid inWorldId, Uuid inActorId, Uuid inCompTypeId, std::string inField, Any inOldVal, Any inNewVal)
            : UndoCommand("MCP: set ParticleComponent field")
            , worldRuntimeId(inWorldId)
            , actorUuid(inActorId)
            , compTypeId(inCompTypeId)
            , fieldName(std::move(inField))
            , oldVal(std::move(inOldVal))
            , newVal(std::move(inNewVal))
        {
        }
        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }
        bool TryDo() override { return Apply(newVal); }
        bool TryUndo() override { return Apply(oldVal); }

    private:
        bool Apply(const Any &val)
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            auto *comp  = actor != nullptr ? actor->GetComponent(compTypeId) : nullptr;
            if (comp == nullptr) {
                return false;
            }
            std::string err;
            return comp->SetPersistentField(fieldName, val, &err);
        }

        Uuid        worldRuntimeId;
        Uuid        actorUuid;
        Uuid        compTypeId;
        std::string fieldName;
        Any         oldVal;
        Any         newVal;
    };

    McpStatus RunAndPush(sky::editor::UndoCommandPtr cmd, std::vector<sky::editor::UndoCommandPtr> &executed, std::string_view errMsg)
    {
        if (!cmd || !cmd->TryDo()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, std::string(errMsg));
        }
        executed.push_back(std::move(cmd));
        return McpStatus::Success();
    }

    McpStatus ApplyParticleFieldOnSceneDocument(sky::editor::SceneDocument               &doc,
                                                const Uuid                               &actorId,
                                                const Uuid                               &compTypeId,
                                                const std::string                        &fieldName,
                                                const Any                                &value,
                                                std::vector<sky::editor::UndoCommandPtr> &executed)
    {
        auto *propSource = doc.GetPropertySource();
        if (propSource == nullptr) {
            return McpStatus::Error(McpErrorCode::UNSUPPORTED, "SceneDocument has no IEditorPropertySource");
        }
        const auto                         objects = propSource->Resolve(actorId);
        const sky::editor::PropertyObject *matched = nullptr;
        for (const auto &obj : objects) {
            if (obj.object == nullptr || obj.type == nullptr) {
                continue;
            }
            if (obj.category == "ParticleComponent" || obj.ownerTypeId == compTypeId ||
                (obj.type->info != nullptr && obj.type->info->name == "ParticleComponentData")) {
                matched = &obj;
                break;
            }
        }
        if (matched == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "ParticleComponent property object not exposed by SceneDocument");
        }
        const auto memIt = matched->type->members.find(fieldName);
        if (memIt == matched->type->members.end()) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "ParticleComponent property not found: " + fieldName);
        }
        sky::editor::PropertyDescriptor desc(matched->object,
                                             &memIt->second,
                                             fieldName,
                                             matched->category.empty() ? std::string("ParticleComponent") : matched->category,
                                             matched->ownerTypeId,
                                             compTypeId);
        if (!propSource->CanEditProperty(actorId, desc)) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "ParticleComponent." + fieldName + " is not editable");
        }
        return RunAndPush(propSource->MakeEditCommand(actorId, desc, value), executed,
                          doc.GetLastError().empty() ? ("failed to set ParticleComponent." + fieldName) : doc.GetLastError());
    }

    struct ParticleAttachOptions {
        bool        spawnActor      = false;
        bool        enableSubSystem = true;
        Uuid        attachToActorUuid;
        Uuid        parentUuid;
        std::string actorName;
        bool        hasTranslation = false;
        bool        hasRotation    = false;
        bool        hasScale       = false;
        Vector3     translation    = VEC3_ZERO;
        Vector3     rotationEuler  = VEC3_ZERO;
        Vector3     scale          = VEC3_ONE;
        std::vector<std::pair<std::string, Any>> fieldOverrides;
    };

    McpStatus ParseParticleAttachOptions(const JsonValue &args, const std::string &displayPath, ParticleAttachOptions &out)
    {
        out                 = {};
        out.spawnActor      = args.HasMember("spawnActor") && args["spawnActor"].IsBool() && args["spawnActor"].GetBool();
        out.enableSubSystem = !args.HasMember("enableSubSystem") || !args["enableSubSystem"].IsBool() || args["enableSubSystem"].GetBool();
        if (args.HasMember("attachToActorUuid") && args["attachToActorUuid"].IsString() &&
            args["attachToActorUuid"].GetStringLength() > 0) {
            out.attachToActorUuid = Uuid::CreateFromString(args["attachToActorUuid"].GetString());
            if (!static_cast<bool>(out.attachToActorUuid)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'attachToActorUuid'");
            }
        }
        if (out.spawnActor && static_cast<bool>(out.attachToActorUuid)) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "specify either 'spawnActor' or 'attachToActorUuid', not both");
        }
        if (args.HasMember("parentUuid") && args["parentUuid"].IsString() && args["parentUuid"].GetStringLength() > 0) {
            out.parentUuid = Uuid::CreateFromString(args["parentUuid"].GetString());
            if (!static_cast<bool>(out.parentUuid)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'parentUuid'");
            }
        }
        if (args.HasMember("actorName") && args["actorName"].IsString() && args["actorName"].GetStringLength() > 0) {
            out.actorName = args["actorName"].GetString();
        } else {
            out.actorName = std::filesystem::path(displayPath).stem().string();
            if (out.actorName.empty()) {
                out.actorName = "ParticleEffect";
            }
        }
        if (args.HasMember("translation")) {
            if (!TryParseVec3Array(args["translation"], out.translation)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'translation' must be a finite 3-number array");
            }
            out.hasTranslation = true;
        }
        if (args.HasMember("rotationEuler")) {
            if (!TryParseVec3Array(args["rotationEuler"], out.rotationEuler)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'rotationEuler' must be a finite 3-number array");
            }
            out.hasRotation = true;
        }
        if (args.HasMember("scale")) {
            if (!TryParseVec3Array(args["scale"], out.scale)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'scale' must be a finite 3-number array");
            }
            out.hasScale = true;
        }

        auto ParseBoolOverride = [&](const char *key) -> McpStatus {
            if (!args.HasMember(key)) {
                return McpStatus::Success();
            }
            if (!args[key].IsBool()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("'") + key + "' must be a boolean");
            }
            out.fieldOverrides.emplace_back(key, Any(args[key].GetBool()));
            return McpStatus::Success();
        };
        if (const auto st = ParseBoolOverride("autoplay"); !st) {
            return st;
        }
        if (const auto st = ParseBoolOverride("loop"); !st) {
            return st;
        }
        if (const auto st = ParseBoolOverride("visible"); !st) {
            return st;
        }
        if (const auto st = ParseBoolOverride("cameraRelative"); !st) {
            return st;
        }
        if (args.HasMember("rateScale")) {
            if (!args["rateScale"].IsNumber() || !std::isfinite(args["rateScale"].GetDouble()) || args["rateScale"].GetDouble() < 0.0) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'rateScale' must be a non-negative finite number");
            }
            out.fieldOverrides.emplace_back("rateScale", Any(static_cast<float>(args["rateScale"].GetDouble())));
        }
        if (args.HasMember("budget")) {
            if (!args["budget"].IsUint()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'budget' must be an unsigned integer");
            }
            out.fieldOverrides.emplace_back("budget", Any(args["budget"].GetUint()));
        }
        if (args.HasMember("cameraOffset")) {
            Vector3 v;
            if (!TryParseVec3Array(args["cameraOffset"], v)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'cameraOffset' must be a finite 3-number array");
            }
            out.fieldOverrides.emplace_back("cameraOffset", Any(v));
        }
        if (args.HasMember("spawnHalfExtent")) {
            Vector3 v;
            if (!TryParseVec3Array(args["spawnHalfExtent"], v) || v.x < 0.f || v.y < 0.f || v.z < 0.f) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'spawnHalfExtent' must be a non-negative 3-number array");
            }
            out.fieldOverrides.emplace_back("spawnHalfExtent", Any(v));
        }
        return McpStatus::Success();
    }

    McpStatus SpawnOrAttachParticleActor(const EditableSceneContext  &ctx,
                                         const ParticleAttachOptions &opts,
                                         const Uuid                  &effectUuid,
                                         Uuid                        &outActorUuid,
                                         bool                        &outSubSystemEnabled)
    {
        outActorUuid        = opts.attachToActorUuid;
        outSubSystemEnabled = false;
        const Uuid compId   = MakeComponentTypeId("ParticleComponent");

        if (ctx.services.beforeSceneEdit) {
            ctx.services.beforeSceneEdit();
        }

        std::vector<sky::editor::UndoCommandPtr> executed;
        auto                                     fail = [&](const McpStatus &st) -> McpStatus {
            RollbackCommands(executed);
            return st;
        };

        std::vector<std::pair<std::string, Any>> fields;
        fields.reserve(1u + opts.fieldOverrides.size());
        fields.emplace_back("effect", Any(effectUuid));
        for (const auto &kv : opts.fieldOverrides) {
            fields.push_back(kv);
        }

        if (ctx.UsesSceneDocumentCommands() && ctx.document->SupportsStructureCommands()) {
            auto *doc = ctx.document;
            if (opts.spawnActor) {
                sky::editor::SceneStructureRequest req;
                req.operation     = sky::editor::SceneStructureOperation::CREATE;
                req.parent        = opts.parentUuid;
                req.createdEntity = Uuid::Create();
                req.name          = opts.actorName;
                if (static_cast<bool>(opts.parentUuid)) {
                    if (auto *pActor = ctx.CurrentWorld()->GetActorByUuid(opts.parentUuid); pActor != nullptr) {
                        req.parentIncarnation = pActor->GetIncarnation();
                    }
                }
                if (!doc->CanStructure(req)) {
                    return fail(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        doc->GetLastError().empty() ? "scene document rejected spawning particle actor" : doc->GetLastError()));
                }
                if (const auto st = RunAndPush(doc->MakeStructureCommand(req), executed, "failed to create actor for particle effect"); !st) {
                    return fail(st);
                }
                outActorUuid = req.createdEntity;

                if (opts.hasTranslation || opts.hasRotation || opts.hasScale) {
                    sky::editor::SceneTransformState trState;
                    if (!doc->ReadTransform(outActorUuid, trState)) {
                        return fail(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "created actor transform state unavailable"));
                    }
                    Transform after = trState.local;
                    if (opts.hasTranslation) {
                        after.translation = opts.translation;
                    }
                    if (opts.hasRotation) {
                        after.rotation.FromEulerYZX(opts.rotationEuler);
                    }
                    if (opts.hasScale) {
                        after.scale = opts.scale;
                    }
                    if (const auto st = RunAndPush(doc->MakeTransformCommand(trState, after), executed, "failed to set actor transform"); !st) {
                        return fail(st);
                    }
                }
            }

            if (opts.enableSubSystem) {
                bool enabled = false;
                if (doc->IsSubSystemEnabled("Particle", enabled) && enabled) {
                    outSubSystemEnabled = true;
                } else if (WorldSubSystemRegistry::Get().IsRegistered(Name("Particle"))) {
                    if (const auto st =
                            RunAndPush(doc->MakeSubSystemEnabledCommand("Particle", true), executed, "failed to enable Particle subsystem");
                        !st) {
                        return fail(st);
                    }
                    outSubSystemEnabled = true;
                }
            } else {
                bool enabled = false;
                if (doc->IsSubSystemEnabled("Particle", enabled)) {
                    outSubSystemEnabled = enabled;
                }
            }

            auto *world = ctx.CurrentWorld();
            auto *actor = world != nullptr ? world->GetActorByUuid(outActorUuid) : nullptr;
            if (actor == nullptr) {
                return fail(McpStatus::Error(McpErrorCode::NOT_FOUND, "target actor not found"));
            }

            if (!actor->HasComponent(compId)) {
                sky::editor::SceneComponentRequest compReq;
                compReq.operation     = sky::editor::SceneComponentOperation::ADD;
                compReq.entity        = outActorUuid;
                compReq.incarnation   = actor->GetIncarnation();
                compReq.componentType = compId;
                compReq.revision      = doc->GetEditRevision();
                if (!doc->CanComponent(compReq)) {
                    return fail(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        doc->GetLastError().empty() ? "scene document rejected adding ParticleComponent" : doc->GetLastError()));
                }
                if (const auto st = RunAndPush(doc->MakeComponentCommand(compReq), executed, "failed to add ParticleComponent"); !st) {
                    return fail(st);
                }
            }

            for (const auto &[fieldName, value] : fields) {
                if (const auto st = ApplyParticleFieldOnSceneDocument(*doc, outActorUuid, compId, fieldName, value, executed); !st) {
                    return fail(st);
                }
            }
        } else {
            auto *world = ctx.CurrentWorld();
            if (world == nullptr) {
                return fail(McpStatus::Error(McpErrorCode::CONFLICT_STATE, "active world unavailable"));
            }
            if (opts.spawnActor) {
                auto newActor = std::make_unique<Actor>(Uuid::Create());
                newActor->SetName(opts.actorName);
                auto *trans = newActor->AddComponent<TransformComponent>();
                if (trans != nullptr && (opts.hasTranslation || opts.hasRotation || opts.hasScale)) {
                    Transform tr = trans->GetLocalTransform();
                    if (opts.hasTranslation) {
                        tr.translation = opts.translation;
                    }
                    if (opts.hasRotation) {
                        tr.rotation.FromEulerYZX(opts.rotationEuler);
                    }
                    if (opts.hasScale) {
                        tr.scale = opts.scale;
                    }
                    trans->SetLocalTransform(tr);
                }
                outActorUuid = newActor->GetUuid();
                if (const auto st = RunAndPush(
                        std::make_unique<DirectSpawnActorCommand>(world->GetRuntimeId(), std::move(newActor), opts.parentUuid), executed,
                        "failed to spawn particle actor");
                    !st) {
                    return fail(st);
                }
            }

            auto *actor = world->GetActorByUuid(outActorUuid);
            if (actor == nullptr) {
                return fail(McpStatus::Error(McpErrorCode::NOT_FOUND, "target actor not found"));
            }
            if (!actor->HasComponent(compId)) {
                if (const auto st = RunAndPush(std::make_unique<DirectAttachComponentCommand>(world->GetRuntimeId(), outActorUuid, compId),
                                               executed, "failed to attach ParticleComponent");
                    !st) {
                    return fail(st);
                }
            }
            auto *comp = actor->GetComponent(compId);
            if (comp == nullptr) {
                return fail(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "ParticleComponent missing after attach"));
            }
            const auto readField = [](ComponentBase *c, const std::string &name) -> Any {
                if (c == nullptr || c->GetPersistentData() == nullptr || c->GetPersistentDataType() == nullptr) {
                    return {};
                }
                const auto *node = GetTypeNode(c->GetPersistentDataType()->registeredId);
                if (node == nullptr) {
                    return {};
                }
                const auto it = node->members.find(name);
                if (it == node->members.end() || !it->second.getterFn) {
                    return {};
                }
                return it->second.getterFn(c->GetPersistentData());
            };
            for (const auto &[fieldName, value] : fields) {
                Any oldVal = readField(comp, fieldName);
                if (const auto st = RunAndPush(std::make_unique<DirectSetPersistentFieldCommand>(
                                                   world->GetRuntimeId(), outActorUuid, compId, fieldName, std::move(oldVal), value),
                                               executed, "failed to set ParticleComponent." + fieldName);
                    !st) {
                    return fail(st);
                }
            }
            outSubSystemEnabled = world->GetSubSystem(Name("Particle")) != nullptr;
        }

        sky::editor::EditorCore::GetCommandService().Execute(
            std::make_unique<PreExecutedBatchCommand>("MCP: particle_create", std::move(executed)));

        if (ctx.services.afterSceneEdit) {
            ctx.services.afterSceneEdit(true);
        }
        if (auto *reg = McpRegistry::Get(); reg != nullptr) {
            reg->NotifyResourceUpdated("sky://world/hierarchy");
            reg->NotifyResourceUpdated("sky://editor/state");
        }
        return McpStatus::Success();
    }

    // Parse a single emitter JSON object by wrapping it into a minimal ParticleEffectDesc document,
    // reusing ParticleEffectSource's exact canonical + shorthand parser without duplicating logic.
    bool ParseSingleEmitterJson(const JsonValue &emitterObj, ParticleEmitterDesc &outEmitter, std::string &outError)
    {
        if (!emitterObj.IsObject()) {
            outError = "emitter entry must be a JSON object";
            return false;
        }
        rapidjson::Document wrapper(rapidjson::kObjectType);
        auto               &alloc = wrapper.GetAllocator();
        wrapper.AddMember("version", 1u, alloc);
        JsonValue emitters(rapidjson::kArrayType);
        JsonValue copy(emitterObj, alloc);
        emitters.PushBack(copy, alloc);
        wrapper.AddMember("emitters", emitters, alloc);

        ParticleEffectDesc parsed;
        if (!ParseParticleSource(ToJson(wrapper), parsed, outError) || parsed.emitters.size() != 1u) {
            if (outError.empty()) {
                outError = "invalid emitter entry";
            }
            return false;
        }
        outEmitter = std::move(parsed.emitters.front());
        return true;
    }

} // namespace

    std::string_view ParticleMcpProvider::GetProviderId() const
    {
        return "particle.editor";
    }

    bool ParticleMcpProvider::Register(McpRegistry &reg)
    {
        const auto owner = GetProviderId();
        bool       ok    = true;

        // Resource: sky://particle/schema (Tier 0)
        {
            McpResourceDesc desc;
            desc.uri          = "sky://particle/schema";
            desc.name         = "Particle Effect Schema";
            desc.description  = "Authoritative .particle module schemas, compiler capabilities, capacity budgets, and procedural texture presets.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();

                AddStr(doc, "sourceExtension", ".particle", alloc);
                doc.AddMember("version", 1u, alloc);

                JsonValue limits(rapidjson::kObjectType);
                limits.AddMember("maxEmitters", MAX_PARTICLE_EMITTERS, alloc);
                limits.AddMember("maxInteractiveTotalCapacity", kMaxInteractiveTotalCapacity, alloc);
                limits.AddMember("maxEmitterCapacity", MAX_PARTICLE_CAPACITY, alloc);
                limits.AddMember("maxModulesPerEmitter", MAX_PARTICLE_MODULES, alloc);
                limits.AddMember("maxRenderersPerEmitter", MAX_PARTICLE_RENDERERS, alloc);
                limits.AddMember("maxCurveKeys", MAX_PARTICLE_KEYS, alloc);
                limits.AddMember("maxWarmupSeconds", static_cast<double>(MAX_PARTICLE_WARMUP_SECONDS), alloc);
                doc.AddMember("limits", limits, alloc);

                auto StrArr = [&](std::initializer_list<const char *> items) {
                    JsonValue arr(rapidjson::kArrayType);
                    for (const char *item : items) {
                        arr.PushBack(JsonValue(item, alloc), alloc);
                    }
                    return arr;
                };

                JsonValue caps(rapidjson::kObjectType);
                caps.AddMember("simTargets", StrArr({"CPU"}), alloc);
                caps.AddMember("spaces", StrArr({"WORLD", "LOCAL"}), alloc);
                caps.AddMember("rendererTypes", StrArr({"SPRITE"}), alloc);
                caps.AddMember("blendModes", StrArr({"ADDITIVE", "ALPHA", "PREMULTIPLIED"}), alloc);
                caps.AddMember("rendererFields", StrArr({"type", "blend", "texture", "velocityStretch"}), alloc);
                caps.AddMember("unsupported", StrArr({"GPU", "CUSTOM", "MESH", "lit", "soft", "PARAMETER", "ATTRIBUTE"}), alloc);
                doc.AddMember("capabilities", caps, alloc);

                JsonValue modules(rapidjson::kArrayType);
                for (const auto &schema : ParticleModuleSchemas()) {
                    JsonValue mod(rapidjson::kObjectType);
                    AddStr(mod, "type", schema.token, alloc);
                    AddStr(mod, "label", schema.label, alloc);
                    JsonValue params(rapidjson::kArrayType);
                    for (const auto &param : schema.parameters) {
                        JsonValue pObj(rapidjson::kObjectType);
                        AddStr(pObj, "name", param.name, alloc);
                        AddStr(pObj, "shape", ParamShapeToString(param.shape), alloc);
                        JsonValue kinds(rapidjson::kArrayType);
                        if (param.kinds & (1u << static_cast<uint32_t>(ParticleValueKind::CONSTANT))) {
                            kinds.PushBack(JsonValue("CONSTANT", alloc), alloc);
                        }
                        if (param.kinds & (1u << static_cast<uint32_t>(ParticleValueKind::RANDOM))) {
                            kinds.PushBack(JsonValue("RANDOM", alloc), alloc);
                        }
                        if (param.kinds & (1u << static_cast<uint32_t>(ParticleValueKind::CURVE))) {
                            kinds.PushBack(JsonValue("CURVE", alloc), alloc);
                        }
                        if (param.kinds & (1u << static_cast<uint32_t>(ParticleValueKind::GRADIENT))) {
                            kinds.PushBack(JsonValue("GRADIENT", alloc), alloc);
                        }
                        pObj.AddMember("kinds", kinds, alloc);
                        params.PushBack(pObj, alloc);
                    }
                    mod.AddMember("parameters", params, alloc);
                    modules.PushBack(mod, alloc);
                }
                doc.AddMember("modules", modules, alloc);

                JsonValue presets(rapidjson::kArrayType);
                for (uint8_t i = 0; i < static_cast<uint8_t>(ParticleTexturePreset::END); ++i) {
                    const auto name = ParticleTexturePresetToString(static_cast<ParticleTexturePreset>(i));
                    presets.PushBack(JsonValue(name.data(), static_cast<rapidjson::SizeType>(name.size()), alloc), alloc);
                }
                doc.AddMember("texturePresets", presets, alloc);

                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // Tool: particle_inspect (Tier 0)
        {
            McpToolDesc desc;
            desc.name        = "particle_inspect";
            desc.description = "Inspect a .particle asset's canonical JSON definition, compile status/diagnostics, emitter summary, and cook state.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"assetUuid":{"type":"string","default":""},"path":{"type":"string","default":""}}})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                sky::editor::EditorAssetItem item;
                if (const auto st = ResolveCatalogAsset(args, item); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                std::string sourceText;
                if (const auto st = ReadSourceTextByUuid(item.uuid, sourceText); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }

                ParticleEffectDesc effect;
                std::string        parseErr;
                const bool         parsedOk = ParseParticleSource(sourceText, effect, parseErr);

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                AddStr(doc, "uuid", item.uuid.ToString(), alloc);
                AddStr(doc, "path", item.path, alloc);
                AddStr(doc, "type", item.type, alloc);
                AddStr(doc, "cookState", CookStateToString(item.state), alloc);
                if (!item.error.empty()) {
                    AddStr(doc, "cookError", item.error, alloc);
                }
                if (!parsedOk) {
                    doc.AddMember("valid", false, alloc);
                    AddStr(doc, "parseError", parseErr, alloc);
                    done(McpToolResult::OkJson(ToJson(doc)));
                    return;
                }

                const auto compiled = CompileParticleEffect(effect);
                doc.AddMember("valid", compiled.succeeded, alloc);
                doc.AddMember("emitterCount", static_cast<uint64_t>(effect.emitters.size()), alloc);
                doc.AddMember("totalCapacity", ComputeTotalCapacity(effect), alloc);
                doc.AddMember("diagnostics", BuildDiagnosticsJson(compiled, alloc), alloc);
                doc.AddMember("emitters", BuildEmitterSummaryJson(effect, alloc), alloc);

                std::string canonical;
                if (WriteParticleSource(effect, canonical)) {
                    rapidjson::Document effectDoc;
                    if (!effectDoc.Parse(canonical.c_str(), canonical.size()).HasParseError() && effectDoc.IsObject()) {
                        JsonValue effectVal(effectDoc, alloc);
                        doc.AddMember("effect", effectVal, alloc);
                    }
                }
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: particle_create (Tier 1)
        {
            McpToolDesc desc;
            desc.name = "particle_create";
            desc.description =
                "Validate, compile, and save a declarative .particle effect, optionally cook it, and optionally spawn/attach a ParticleComponent actor via SceneDocument.";
            desc.inputSchemaJson =
                R"json({"type":"object","properties":{"path":{"type":"string","description":"Writable mount path, e.g. Project/Effects/campfire.particle"},"effect":{"type":"object"},"effectJson":{"type":"string"},"overwrite":{"type":"boolean","default":true},"cook":{"type":"boolean","default":true},"spawnActor":{"type":"boolean","default":false},"attachToActorUuid":{"type":"string","default":""},"enableSubSystem":{"type":"boolean","default":true},"actorName":{"type":"string","default":""},"parentUuid":{"type":"string","default":""},"translation":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"rotationEuler":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Euler rotation in degrees (YZX order)"},"scale":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"autoplay":{"type":"boolean"},"loop":{"type":"boolean"},"visible":{"type":"boolean"},"rateScale":{"type":"number","minimum":0},"budget":{"type":"integer","minimum":0},"cameraRelative":{"type":"boolean"},"cameraOffset":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"spawnHalfExtent":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}},"required":["path"]})json";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("path") || !args["path"].IsString() ||
                    args["path"].GetStringLength() == 0) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected non-empty string 'path'")));
                    return;
                }
                std::string effectText;
                if (args.HasMember("effect") && args["effect"].IsObject()) {
                    effectText = ToJson(args["effect"]);
                } else if (args.HasMember("effectJson") && args["effectJson"].IsString()) {
                    effectText = args["effectJson"].GetString();
                } else {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected object 'effect' or string 'effectJson'")));
                    return;
                }

                ParticleEffectDesc effect;
                std::string        parseErr;
                if (!ParseParticleSource(effectText, effect, parseErr)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, parseErr)));
                    return;
                }
                ParticleCompileResult compiled;
                if (const auto cSt = ValidateAndCompileParticleEffect(effect, compiled); !cSt) {
                    done(McpToolResult::FromError(cSt));
                    return;
                }
                std::string canonical;
                if (!WriteParticleSource(effect, canonical)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to serialize canonical .particle source")));
                    return;
                }

                std::string displayPath = args["path"].GetString();
                if (!EndsWithCaseInsensitive(displayPath, ".particle")) {
                    displayPath += ".particle";
                }
                bool overwrite = true;
                bool cookFlag  = true;
                if (!ParseOptionalBool(args, "overwrite", true, overwrite) || !ParseOptionalBool(args, "cook", true, cookFlag)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'overwrite' and 'cook' must be booleans")));
                    return;
                }

                ParticleAttachOptions attachOpts;
                if (const auto aSt = ParseParticleAttachOptions(args, displayPath, attachOpts); !aSt) {
                    done(McpToolResult::FromError(aSt));
                    return;
                }
                const bool           needsScene = attachOpts.spawnActor || static_cast<bool>(attachOpts.attachToActorUuid);
                EditableSceneContext sceneCtx;
                if (needsScene) {
                    if (const auto sSt = RequireEditableScene(sceneCtx); !sSt) {
                        done(McpToolResult::FromError(sSt));
                        return;
                    }
                    auto *world = sceneCtx.CurrentWorld();
                    if (static_cast<bool>(attachOpts.attachToActorUuid) &&
                        world->GetActorByUuid(attachOpts.attachToActorUuid) == nullptr) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "attachToActorUuid not found")));
                        return;
                    }
                    if (static_cast<bool>(attachOpts.parentUuid) && world->GetActorByUuid(attachOpts.parentUuid) == nullptr) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "parentUuid not found")));
                        return;
                    }
                }

                auto *mutSvc = sky::editor::AssetMutationService::Get();
                if (mutSvc == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable")));
                    return;
                }
                Uuid expectedOwner;
                if (const auto wSt = CheckWritableDisplayPath(displayPath, overwrite, expectedOwner); !wSt) {
                    done(McpToolResult::FromError(wSt));
                    return;
                }

                Uuid       savedUuid;
                const auto saveSt = mutSvc->SaveGeneratedSource(displayPath, expectedOwner, canonical, savedUuid);
                if (!static_cast<bool>(saveSt) || !static_cast<bool>(savedUuid)) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        saveSt.message.empty() ? "failed to save .particle source" : saveSt.message)));
                    return;
                }

                bool cookQueued = false;
                if (cookFlag) {
                    if (auto *cookSvc = sky::editor::AssetCookService::Get(); cookSvc != nullptr) {
                        cookSvc->RequestCook(savedUuid);
                        cookQueued = true;
                    }
                }

                Uuid actorUuid;
                bool particleSubSystemEnabled = false;
                if (needsScene) {
                    if (const auto scSt = SpawnOrAttachParticleActor(sceneCtx, attachOpts, savedUuid, actorUuid, particleSubSystemEnabled);
                        !scSt) {
                        done(McpToolResult::FromError(scSt));
                        return;
                    }
                }

                const uint64_t totalCapacity = ComputeTotalCapacity(effect);
                LOG_I(AUDIT_TAG, "tool=particle_create path=%s uuid=%s emitters=%u capacity=%llu",
                      displayPath.c_str(), savedUuid.ToString().c_str(), static_cast<uint32_t>(effect.emitters.size()),
                      static_cast<unsigned long long>(totalCapacity));

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", savedUuid.ToString(), alloc);
                AddStr(outDoc, "path", displayPath, alloc);
                outDoc.AddMember("emitterCount", static_cast<uint64_t>(effect.emitters.size()), alloc);
                outDoc.AddMember("totalCapacity", totalCapacity, alloc);
                outDoc.AddMember("cookQueued", cookQueued, alloc);
                outDoc.AddMember("emitters", BuildEmitterSummaryJson(effect, alloc), alloc);
                if (static_cast<bool>(actorUuid)) {
                    AddStr(outDoc, "actorUuid", actorUuid.ToString(), alloc);
                    outDoc.AddMember("particleSubSystemEnabled", particleSubSystemEnabled, alloc);
                }
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: particle_edit (Tier 1)
        {
            McpToolDesc desc;
            desc.name = "particle_edit";
            desc.description =
                "Incrementally patch an existing .particle effect (upsertEmitters, removeEmitterNames, fixedBounds, or replaceEffect) while preserving its asset UUID.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"assetUuid":{"type":"string","default":""},"path":{"type":"string","default":""},"patch":{"type":"object"},"patchJson":{"type":"string"},"cook":{"type":"boolean","default":true}}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                bool cookFlag = true;
                if (!ParseOptionalBool(args, "cook", true, cookFlag)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'cook' must be a boolean")));
                    return;
                }
                sky::editor::EditorAssetItem item;
                if (const auto st = ResolveCatalogAsset(args, item); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                if (!item.writable) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::CONFLICT_STATE, "particle asset is read-only: " + item.path)));
                    return;
                }

                rapidjson::Document patchDoc;
                const JsonValue    *patchObj = nullptr;
                if (args.HasMember("patch") && args["patch"].IsObject()) {
                    patchObj = &args["patch"];
                } else if (args.HasMember("patchJson") && args["patchJson"].IsString()) {
                    if (!ParseObjectArgs(args["patchJson"].GetString(), patchDoc)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'patchJson' must be a JSON object")));
                        return;
                    }
                    patchObj = &patchDoc;
                } else {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected object 'patch' or string 'patchJson'")));
                    return;
                }

                std::string existingText;
                if (const auto st = ReadSourceTextByUuid(item.uuid, existingText); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                ParticleEffectDesc effect;
                std::string        parseErr;
                if (!ParseParticleSource(existingText, effect, parseErr)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "existing .particle source is invalid: " + parseErr)));
                    return;
                }

                if (patchObj->HasMember("replaceEffect")) {
                    if (!(*patchObj)["replaceEffect"].IsObject()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'replaceEffect' must be a JSON object")));
                        return;
                    }
                    ParticleEffectDesc replaced;
                    if (!ParseParticleSource(ToJson((*patchObj)["replaceEffect"]), replaced, parseErr)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, parseErr)));
                        return;
                    }
                    effect = std::move(replaced);
                }

                if (patchObj->HasMember("fixedBounds")) {
                    const auto &b = (*patchObj)["fixedBounds"];
                    Vector3     bMin, bMax;
                    if (!b.IsObject() || !b.HasMember("min") || !b.HasMember("max") || !TryParseVec3Array(b["min"], bMin) ||
                        !TryParseVec3Array(b["max"], bMax)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'fixedBounds' requires finite 3-number 'min' and 'max'")));
                        return;
                    }
                    effect.fixedBounds.min = bMin;
                    effect.fixedBounds.max = bMax;
                    if (!effect.fixedBounds.Valid()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'fixedBounds' min must be <= max")));
                        return;
                    }
                }

                if (patchObj->HasMember("removeEmitterNames")) {
                    const auto &rem = (*patchObj)["removeEmitterNames"];
                    if (!rem.IsArray()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'removeEmitterNames' must be a string array")));
                        return;
                    }
                    for (const auto &entry : rem.GetArray()) {
                        if (!entry.IsString()) {
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'removeEmitterNames' entries must be strings")));
                            return;
                        }
                        const std::string_view target(entry.GetString(), entry.GetStringLength());
                        effect.emitters.erase(std::remove_if(effect.emitters.begin(), effect.emitters.end(),
                                                             [&](const ParticleEmitterDesc &e) { return e.name.GetStr() == target; }),
                                              effect.emitters.end());
                    }
                }

                if (patchObj->HasMember("upsertEmitters")) {
                    const auto &ups = (*patchObj)["upsertEmitters"];
                    if (!ups.IsArray()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'upsertEmitters' must be an array")));
                        return;
                    }
                    for (const auto &entry : ups.GetArray()) {
                        ParticleEmitterDesc parsedEmitter;
                        std::string         eErr;
                        if (!ParseSingleEmitterJson(entry, parsedEmitter, eErr)) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, eErr)));
                            return;
                        }
                        const auto it = std::find_if(effect.emitters.begin(), effect.emitters.end(),
                                                     [&](const ParticleEmitterDesc &e) { return e.name == parsedEmitter.name; });
                        if (it != effect.emitters.end()) {
                            *it = std::move(parsedEmitter);
                        } else {
                            effect.emitters.push_back(std::move(parsedEmitter));
                        }
                    }
                }

                ParticleCompileResult compiled;
                if (const auto cSt = ValidateAndCompileParticleEffect(effect, compiled); !cSt) {
                    done(McpToolResult::FromError(cSt));
                    return;
                }
                std::string canonical;
                if (!WriteParticleSource(effect, canonical)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to serialize canonical .particle source")));
                    return;
                }

                auto *mutSvc = sky::editor::AssetMutationService::Get();
                if (mutSvc == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable")));
                    return;
                }
                Uuid       savedUuid;
                const auto saveSt = mutSvc->SaveGeneratedSource(item.path, item.uuid, canonical, savedUuid);
                if (!static_cast<bool>(saveSt) || savedUuid != item.uuid) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        saveSt.message.empty() ? "failed to save patched .particle source" : saveSt.message)));
                    return;
                }

                bool cookQueued = false;
                if (cookFlag) {
                    if (auto *cookSvc = sky::editor::AssetCookService::Get(); cookSvc != nullptr) {
                        cookSvc->RequestCook(savedUuid);
                        cookQueued = true;
                    }
                }

                const uint64_t totalCapacity = ComputeTotalCapacity(effect);
                LOG_I(AUDIT_TAG, "tool=particle_edit path=%s uuid=%s emitters=%u capacity=%llu",
                      item.path.c_str(), savedUuid.ToString().c_str(), static_cast<uint32_t>(effect.emitters.size()),
                      static_cast<unsigned long long>(totalCapacity));

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", savedUuid.ToString(), alloc);
                AddStr(outDoc, "path", item.path, alloc);
                outDoc.AddMember("emitterCount", static_cast<uint64_t>(effect.emitters.size()), alloc);
                outDoc.AddMember("totalCapacity", totalCapacity, alloc);
                outDoc.AddMember("cookQueued", cookQueued, alloc);
                outDoc.AddMember("emitters", BuildEmitterSummaryJson(effect, alloc), alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: particle_create_texture (Tier 1)
        {
            McpToolDesc desc;
            desc.name = "particle_create_texture";
            desc.description =
                "Procedurally generate a deterministic RGBA8 particle sprite PNG texture (soft_circle, glow, spark, smoke_puff, ring, streak; optional SubUV atlas), save it to a writable mount, and optionally cook it.";
            desc.inputSchemaJson =
                R"json({"type":"object","properties":{"path":{"type":"string","description":"Writable mount path, e.g. Project/Textures/fire_glow.png"},"preset":{"type":"string","enum":["soft_circle","glow","spark","smoke_puff","ring","streak"],"default":"soft_circle"},"size":{"type":"integer","minimum":32,"maximum":512,"default":128},"softness":{"type":"number","minimum":0.05,"maximum":1.0,"default":0.5},"exponent":{"type":"number","minimum":0.25,"maximum":8.0,"default":2.0},"seed":{"type":"integer","minimum":0,"default":1337},"subUvCols":{"type":"integer","minimum":1,"maximum":4,"default":1},"subUvRows":{"type":"integer","minimum":1,"maximum":4,"default":1},"premultiplyAlpha":{"type":"boolean","default":false},"overwrite":{"type":"boolean","default":true},"cook":{"type":"boolean","default":true}},"required":["path"]})json";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("path") || !args["path"].IsString() ||
                    args["path"].GetStringLength() == 0) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected non-empty string 'path'")));
                    return;
                }

                ParticleTextureDesc texDesc;
                if (args.HasMember("preset")) {
                    if (!args["preset"].IsString()) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'preset' must be a string")));
                        return;
                    }
                    texDesc.preset = ParseParticleTexturePreset(args["preset"].GetString());
                    if (texDesc.preset >= ParticleTexturePreset::END) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INVALID_REQUEST,
                            std::string("unsupported texture preset: ") + args["preset"].GetString())));
                        return;
                    }
                }
                if (args.HasMember("size")) {
                    if (!args["size"].IsUint()) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'size' must be an integer in [32, 512]")));
                        return;
                    }
                    texDesc.size = args["size"].GetUint();
                }
                if (args.HasMember("softness")) {
                    if (!args["softness"].IsNumber()) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'softness' must be a number")));
                        return;
                    }
                    texDesc.softness = static_cast<float>(args["softness"].GetDouble());
                }
                if (args.HasMember("exponent")) {
                    if (!args["exponent"].IsNumber()) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'exponent' must be a number")));
                        return;
                    }
                    texDesc.exponent = static_cast<float>(args["exponent"].GetDouble());
                }
                if (args.HasMember("seed")) {
                    if (!args["seed"].IsUint()) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'seed' must be an unsigned integer")));
                        return;
                    }
                    texDesc.seed = args["seed"].GetUint();
                }
                if (args.HasMember("subUvCols")) {
                    if (!args["subUvCols"].IsUint()) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'subUvCols' must be in [1, 4]")));
                        return;
                    }
                    texDesc.subUvCols = args["subUvCols"].GetUint();
                }
                if (args.HasMember("subUvRows")) {
                    if (!args["subUvRows"].IsUint()) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'subUvRows' must be in [1, 4]")));
                        return;
                    }
                    texDesc.subUvRows = args["subUvRows"].GetUint();
                }
                if (!ParseOptionalBool(args, "premultiplyAlpha", false, texDesc.premultiplyAlpha)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'premultiplyAlpha' must be a boolean")));
                    return;
                }

                std::vector<uint8_t> pngBytes;
                uint32_t             width  = 0;
                uint32_t             height = 0;
                std::string          genErr;
                if (!GenerateParticleTexturePng(texDesc, pngBytes, width, height, genErr)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, genErr)));
                    return;
                }

                std::string displayPath = args["path"].GetString();
                if (!EndsWithCaseInsensitive(displayPath, ".png")) {
                    displayPath += ".png";
                }
                bool overwrite = true;
                bool cookFlag  = true;
                if (!ParseOptionalBool(args, "overwrite", true, overwrite) || !ParseOptionalBool(args, "cook", true, cookFlag)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'overwrite' and 'cook' must be booleans")));
                    return;
                }

                auto *mutSvc = sky::editor::AssetMutationService::Get();
                if (mutSvc == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable")));
                    return;
                }
                Uuid expectedOwner;
                if (const auto wSt = CheckWritableDisplayPath(displayPath, overwrite, expectedOwner); !wSt) {
                    done(McpToolResult::FromError(wSt));
                    return;
                }

                Uuid                   savedUuid;
                const std::string_view binaryView(reinterpret_cast<const char *>(pngBytes.data()), pngBytes.size());
                const auto             saveSt = mutSvc->SaveGeneratedSource(displayPath, expectedOwner, binaryView, savedUuid);
                if (!static_cast<bool>(saveSt) || !static_cast<bool>(savedUuid)) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE,
                        saveSt.message.empty() ? "failed to save procedural particle PNG texture" : saveSt.message)));
                    return;
                }

                bool cookQueued = false;
                if (cookFlag) {
                    if (auto *cookSvc = sky::editor::AssetCookService::Get(); cookSvc != nullptr) {
                        cookSvc->RequestCook(savedUuid);
                        cookQueued = true;
                    }
                }

                LOG_I(AUDIT_TAG, "tool=particle_create_texture path=%s uuid=%s preset=%.*s size=%ux%u bytes=%zu",
                      displayPath.c_str(), savedUuid.ToString().c_str(),
                      static_cast<int>(ParticleTexturePresetToString(texDesc.preset).size()),
                      ParticleTexturePresetToString(texDesc.preset).data(), width, height, pngBytes.size());

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", savedUuid.ToString(), alloc);
                AddStr(outDoc, "path", displayPath, alloc);
                AddStr(outDoc, "preset", ParticleTexturePresetToString(texDesc.preset), alloc);
                outDoc.AddMember("width", width, alloc);
                outDoc.AddMember("height", height, alloc);
                outDoc.AddMember("subUvCols", texDesc.subUvCols, alloc);
                outDoc.AddMember("subUvRows", texDesc.subUvRows, alloc);
                outDoc.AddMember("byteSize", static_cast<uint64_t>(pngBytes.size()), alloc);
                outDoc.AddMember("cookQueued", cookQueued, alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        return ok;
    }

    void ParticleMcpProvider::Unregister(McpRegistry &reg)
    {
        reg.UnregisterByOwner(GetProviderId());
    }

} // namespace sky::particle::editor
