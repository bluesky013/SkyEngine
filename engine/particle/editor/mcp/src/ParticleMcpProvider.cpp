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
#include <framework/interface/Interface.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <mcp/McpRegistry.h>
#include <mcp/McpSchemaBuilder.h>
#include <particle/ParticleCompiler.h>
#include <particle/ParticleGpuContract.h>
#include <particle/ParticleState.h>
#include <particle/ParticleSystemDesc.h>
#include <particle/assets/ParticleReflectJson.h>
#include <particle/assets/ParticleReflection.h>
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
#include <unordered_set>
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
    using sky::mcp::McpSchemaBuilder;
    using sky::mcp::McpSchemaOptions;
    using sky::mcp::McpStatus;
    using sky::mcp::McpToolDesc;
    using sky::mcp::McpToolInvocation;
    using sky::mcp::McpToolResult;

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

    constexpr uint32_t kMaxInteractiveTotalCapacity = 250000u;

    std::string ToJson(const JsonValue &val)
    {
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        val.Accept(writer);
        return std::string(buf.GetString(), buf.GetSize());
    }

    const char *NonNullData(std::string_view sv) noexcept
    {
        return sv.empty() ? "" : sv.data();
    }

    void AddStr(JsonValue &obj, const char *key, std::string_view val, JsonAlloc &alloc)
    {
        JsonValue k(key ? key : "", alloc);
        JsonValue v(NonNullData(val), static_cast<rapidjson::SizeType>(val.size()), alloc);
        obj.AddMember(k, v, alloc);
    }

    bool ParseJsonInto(std::string_view text, JsonValue &outVal, JsonAlloc &alloc)
    {
        if (text.empty())
            return false;
        rapidjson::Document tmp;
        tmp.Parse(text.data(), text.size());
        if (tmp.HasParseError())
            return false;
        outVal.CopyFrom(tmp, alloc);
        return true;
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
        if (text.size() < suffix.size())
            return false;
        const size_t offset = text.size() - suffix.size();
        for (size_t i = 0; i < suffix.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(text[offset + i])) != std::tolower(static_cast<unsigned char>(suffix[i])))
                return false;
        }
        return true;
    }

    bool TryParseVec3Array(const JsonValue &val, Vector3 &out)
    {
        if (!val.IsArray() || val.Size() != 3u)
            return false;
        for (uint32_t i = 0; i < 3u; ++i) {
            if (!val[i].IsNumber() || !std::isfinite(val[i].GetDouble()))
                return false;
        }
        out = Vector3{static_cast<float>(val[0].GetDouble()), static_cast<float>(val[1].GetDouble()), static_cast<float>(val[2].GetDouble())};
        return true;
    }

    bool ParseOptionalBool(const JsonValue &args, const char *key, bool defaultVal, bool &outVal)
    {
        outVal = defaultVal;
        if (!args.HasMember(key))
            return true;
        if (!args[key].IsBool())
            return false;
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

    bool ParseStageKey(std::string_view key, ParticleStage &outStage) noexcept
    {
        if (key == "emitterInit" || key == "EMITTER_INIT") {
            outStage = ParticleStage::EMITTER_INIT;
            return true;
        }
        if (key == "emitterUpdate" || key == "EMITTER_UPDATE") {
            outStage = ParticleStage::EMITTER_UPDATE;
            return true;
        }
        if (key == "particleSpawn" || key == "PARTICLE_SPAWN") {
            outStage = ParticleStage::PARTICLE_SPAWN;
            return true;
        }
        if (key == "solverUpdate" || key == "SOLVER_UPDATE") {
            outStage = ParticleStage::SOLVER_UPDATE;
            return true;
        }
        if (key == "renderers" || key == "RENDER") {
            outStage = ParticleStage::RENDER;
            return true;
        }
        return false;
    }

    std::vector<ParticleStageOpNode> *StageOpVec(ParticleEmitterDesc &em, ParticleStage stage) noexcept
    {
        switch (stage) {
        case ParticleStage::EMITTER_INIT:   return &em.emitterInit;
        case ParticleStage::EMITTER_UPDATE: return &em.emitterUpdate;
        case ParticleStage::PARTICLE_SPAWN: return &em.particleSpawn;
        case ParticleStage::SOLVER_UPDATE:  return &em.solverUpdate;
        default:                            return nullptr;
        }
    }

    uint64_t ComputeTotalCapacity(const ParticleSystemDesc &sys)
    {
        uint64_t total = 0u;
        for (const auto &em : sys.emitters)
            total += em.capacity;
        return total;
    }

    McpStatus ValidateAndCompileSystem(const ParticleSystemDesc &sys, ParticleCompileResult &outCompiled)
    {
        outCompiled = CompileParticleSystem(sys);
        if (!outCompiled.succeeded) {
            std::string msg = "particle system compilation failed";
            if (!outCompiled.diagnostics.empty()) {
                const auto &d = outCompiled.diagnostics.front();
                msg           = "emitter[" + std::to_string(d.emitterIndex) + "]: " + d.message;
            }
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, msg);
        }
        const uint64_t totalCap = ComputeTotalCapacity(sys);
        if (totalCap > kMaxInteractiveTotalCapacity) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST,
                                    "total particle capacity (" + std::to_string(totalCap) + ") exceeds interactive budget (" +
                                        std::to_string(kMaxInteractiveTotalCapacity) + ")");
        }
        return McpStatus::Success();
    }

    JsonValue BuildDiagnosticsJson(const ParticleCompileResult &compiled, JsonAlloc &alloc)
    {
        JsonValue arr(rapidjson::kArrayType);
        for (const auto &d : compiled.diagnostics) {
            JsonValue obj(rapidjson::kObjectType);
            obj.AddMember("emitterIndex", d.emitterIndex, alloc);
            AddStr(obj, "stage", ParticleEnumToString(d.stage), alloc);
            obj.AddMember("opIndex", d.opIndex, alloc);
            AddStr(obj, "message", d.message, alloc);
            arr.PushBack(obj, alloc);
        }
        return arr;
    }

    JsonValue BuildEmitterSummaryJson(const ParticleEmitterDesc &em, const CompiledEmitterProgram *compiled, JsonAlloc &alloc)
    {
        JsonValue obj(rapidjson::kObjectType);
        AddStr(obj, "name", em.name.GetStr(), alloc);
        obj.AddMember("enabled", em.enabled, alloc);
        AddStr(obj, "simTarget", ParticleEnumToString(em.simTarget), alloc);
        AddStr(obj, "simSpace", ParticleEnumToString(em.simSpace), alloc);
        obj.AddMember("capacity", em.capacity, alloc);
        obj.AddMember("emitterInitCount", static_cast<uint64_t>(em.emitterInit.size()), alloc);
        obj.AddMember("emitterUpdateCount", static_cast<uint64_t>(em.emitterUpdate.size()), alloc);
        obj.AddMember("particleSpawnCount", static_cast<uint64_t>(em.particleSpawn.size()), alloc);
        obj.AddMember("solverUpdateCount", static_cast<uint64_t>(em.solverUpdate.size()), alloc);
        obj.AddMember("rendererCount", static_cast<uint64_t>(em.renderers.size()), alloc);
        obj.AddMember("subEmitterCount", static_cast<uint64_t>(em.subEmitters.size()), alloc);
        if (compiled) {
            obj.AddMember("programHash", compiled->hash, alloc);
            obj.AddMember("gpuOpCount", static_cast<uint64_t>(compiled->opStream.size()), alloc);
            obj.AddMember("paramArenaFloat4s", static_cast<uint64_t>(compiled->paramArena.size()), alloc);
            obj.AddMember("dynamicFloat4Count", compiled->dynamicFloat4Count, alloc);
            obj.AddMember("lutRows", compiled->lutAtlas.rowCount, alloc);
            obj.AddMember("estimatedGpuBytes", compiled->estimatedGpuBytes, alloc);
        }
        return obj;
    }

    JsonValue BuildCompiledSummaryJson(const ParticleSystemDesc &sys, const ParticleCompileResult &compiled, JsonAlloc &alloc)
    {
        JsonValue obj(rapidjson::kObjectType);
        obj.AddMember("succeeded", compiled.succeeded, alloc);
        obj.AddMember("systemHash", compiled.system.hash, alloc);
        uint64_t totalGpuBytes = 0u;
        JsonValue emArr(rapidjson::kArrayType);
        for (size_t i = 0; i < sys.emitters.size(); ++i) {
            const CompiledEmitterProgram *prog =
                (compiled.succeeded && i < compiled.system.emitters.size()) ? &compiled.system.emitters[i] : nullptr;
            if (prog)
                totalGpuBytes += prog->estimatedGpuBytes;
            emArr.PushBack(BuildEmitterSummaryJson(sys.emitters[i], prog, alloc), alloc);
        }
        obj.AddMember("totalCapacity", ComputeTotalCapacity(sys), alloc);
        obj.AddMember("totalEstimatedGpuBytes", totalGpuBytes, alloc);
        obj.AddMember("emitters", emArr, alloc);
        obj.AddMember("diagnostics", BuildDiagnosticsJson(compiled, alloc), alloc);
        return obj;
    }

    McpStatus ResolveCatalogAsset(const JsonValue &args, sky::editor::EditorAssetItem &outItem)
    {
        auto *catalog = sky::editor::EditorAssetCatalog::Get();
        if (catalog == nullptr)
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "EditorAssetCatalog unavailable");
        if (args.HasMember("assetUuid") && args["assetUuid"].IsString() && args["assetUuid"].GetStringLength() > 0) {
            const Uuid id = Uuid::CreateFromString(args["assetUuid"].GetString());
            if (!static_cast<bool>(id))
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'assetUuid'");
            if (!catalog->Find(id, outItem))
                return McpStatus::Error(McpErrorCode::NOT_FOUND, "particle asset not found for uuid");
        } else if (args.HasMember("path") && args["path"].IsString() && args["path"].GetStringLength() > 0) {
            if (!catalog->FindByPath(args["path"].GetString(), outItem))
                return McpStatus::Error(McpErrorCode::NOT_FOUND,
                                        std::string("particle asset not found at path: ") + args["path"].GetString());
        } else {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected 'assetUuid' or 'path'");
        }
        if (!EndsWithCaseInsensitive(outItem.path, ".particle") && outItem.type != "ParticleEffect")
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "asset is not a .particle system: " + outItem.path);
        return McpStatus::Success();
    }

    McpStatus ReadSourceTextByUuid(const Uuid &uuid, std::string &outText)
    {
        auto *db = AssetDataBase::Get();
        if (db == nullptr)
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetDataBase unavailable");
        std::string absPath;
        if (!db->GetAbsoluteSourcePath(uuid, absPath) || absPath.empty())
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "source file path unavailable for asset");
        std::ifstream ifs(absPath, std::ios::binary);
        if (!ifs)
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "failed to open source file: " + absPath);
        outText.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
        if (outText.empty() || outText.size() > MAX_PARTICLE_SOURCE_BYTES)
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "particle source file is empty or exceeds size limit");
        return McpStatus::Success();
    }

    McpStatus CheckWritableDisplayPath(const std::string &displayPath, bool overwrite, Uuid &outExpectedOwner)
    {
        outExpectedOwner = {};
        if (auto *catalog = sky::editor::EditorAssetCatalog::Get(); catalog != nullptr) {
            sky::editor::EditorAssetItem existing;
            if (catalog->FindByPath(displayPath, existing)) {
                if (!existing.writable)
                    return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "target mount is read-only: " + displayPath);
                if (!overwrite)
                    return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "asset already exists and overwrite=false: " + displayPath);
                outExpectedOwner = existing.uuid;
            }
        }
        return McpStatus::Success();
    }

    // ---- SceneDocument-first editable scene helpers ----

    struct EditableSceneContext {
        sky::editor::EditorHostServices services;
        sky::editor::SceneDocument     *document = nullptr;
        World                          *world    = nullptr;

        bool UsesSceneDocumentCommands() const { return document != nullptr && !document->AllowsDirectWorldEditing(); }
        World *CurrentWorld() const
        {
            if (document != nullptr)
                return document->GetWorld();
            const auto *worldCtx = sky::editor::EditorWorldContext::Get();
            return worldCtx != nullptr ? worldCtx->GetWorld() : world;
        }
    };

    McpStatus RequireEditableScene(EditableSceneContext &ctx)
    {
        ctx.services = sky::editor::EditorHostServiceRegistry::Get()->GetServices();
        if (ctx.services.playSession != nullptr && ctx.services.playSession->GetState() != sky::editor::PlayState::Editing)
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "cannot modify scene while Play-In-Editor is active");
        if (ctx.services.getSceneDocument)
            ctx.document = ctx.services.getSceneDocument();
        if (ctx.document != nullptr) {
            if (ctx.document->IsReadOnly()) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        ctx.document->GetLastError().empty() ? "active scene document is read-only"
                                                                             : ctx.document->GetLastError());
            }
            ctx.world = ctx.document->GetWorld();
            if (ctx.world == nullptr)
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "active scene document has no world");
            return McpStatus::Success();
        }
        const auto *worldCtx = sky::editor::EditorWorldContext::Get();
        if (worldCtx == nullptr || worldCtx->GetWorld() == nullptr)
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "no active editor world");
        if (!worldCtx->IsEditable())
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "active editor world is read-only");
        ctx.world = worldCtx->GetWorld();
        return McpStatus::Success();
    }

    World *ResolveActiveWorldForRead()
    {
        const auto services = sky::editor::EditorHostServiceRegistry::Get()->GetServices();
        if (services.playSession != nullptr && services.playSession->GetWorld().Get() != nullptr)
            return services.playSession->GetWorld().Get();
        if (services.getSceneDocument) {
            if (auto *doc = services.getSceneDocument(); doc != nullptr && doc->GetWorld() != nullptr)
                return doc->GetWorld();
        }
        const auto *worldCtx = sky::editor::EditorWorldContext::Get();
        return worldCtx != nullptr ? worldCtx->GetWorld() : nullptr;
    }

    World *ResolveBoundEditableWorld(const Uuid &expectedRuntimeId)
    {
        const auto services = sky::editor::EditorHostServiceRegistry::Get()->GetServices();
        if (services.playSession != nullptr && services.playSession->GetState() != sky::editor::PlayState::Editing)
            return nullptr;
        const auto *worldCtx = sky::editor::EditorWorldContext::Get();
        if (worldCtx == nullptr || !worldCtx->IsEditable() || worldCtx->GetWorld() == nullptr)
            return nullptr;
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
            size_t done = 0u;
            for (; done < children.size(); ++done) {
                if (!children[done] || !children[done]->TryDo()) {
                    for (size_t k = done; k > 0u; --k)
                        (void)children[k - 1u]->TryUndo();
                    return false;
                }
            }
            return true;
        }
        bool TryUndo() override
        {
            bool allOk = true;
            for (size_t i = children.size(); i > 0u; --i) {
                if (!children[i - 1u] || !children[i - 1u]->TryUndo())
                    allOk = false;
            }
            return allOk;
        }

    private:
        std::vector<sky::editor::UndoCommandPtr> children;
        bool                                     firstDo = true;
    };

    void RollbackCommands(std::vector<sky::editor::UndoCommandPtr> &executed)
    {
        for (size_t i = executed.size(); i > 0u; --i) {
            if (executed[i - 1u])
                (void)executed[i - 1u]->TryUndo();
        }
        executed.clear();
    }

    class DirectSpawnActorCommand final : public sky::editor::UndoCommand {
    public:
        DirectSpawnActorCommand(Uuid inWorldId, std::unique_ptr<Actor> inActor, Uuid inParentUuid)
            : UndoCommand("MCP: spawn particle actor")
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
            if (world == nullptr || detachedActor == nullptr)
                return false;
            Actor *attached = world->TryAttachToWorld(detachedActor);
            if (attached == nullptr)
                return false;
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
            if (actor == nullptr)
                return false;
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
            : UndoCommand("MCP: attach ParticleComponent"), worldRuntimeId(inWorldId), actorUuid(inActorId), compTypeId(inCompTypeId)
        {
        }
        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }
        bool TryDo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr || actor->HasComponent(compTypeId))
                return false;
            if (detached == nullptr) {
                detached = ComponentFactory::Get()->Create(compTypeId);
                if (detached == nullptr)
                    return false;
            }
            return actor->AttachComponent(detached);
        }
        bool TryUndo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr)
                return false;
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
            if (comp == nullptr)
                return false;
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

    class DirectSetTransformCommand final : public sky::editor::UndoCommand {
    public:
        DirectSetTransformCommand(const Uuid &inWorldId, const Uuid &inActorUuid, const Transform &inBefore, const Transform &inAfter)
            : UndoCommand("Set Particle Actor Transform"), worldRuntimeId(inWorldId), actorUuid(inActorUuid), before(inBefore), after(inAfter)
        {
        }
        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }
        bool TryDo() override { return Apply(after); }
        bool TryUndo() override { return Apply(before); }

    private:
        bool Apply(const Transform &tr)
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            auto *trans = actor != nullptr ? actor->GetComponent<TransformComponent>() : nullptr;
            if (trans == nullptr)
                return false;
            trans->SetLocalTransform(tr);
            return true;
        }

        Uuid      worldRuntimeId;
        Uuid      actorUuid;
        Transform before;
        Transform after;
    };

    McpStatus RunAndPush(sky::editor::UndoCommandPtr cmd, std::vector<sky::editor::UndoCommandPtr> &executed, std::string_view errMsg)
    {
        if (!cmd || !cmd->TryDo())
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, std::string(errMsg));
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
        if (propSource == nullptr)
            return McpStatus::Error(McpErrorCode::UNSUPPORTED, "SceneDocument has no IEditorPropertySource");
        const auto                         objects = propSource->Resolve(actorId);
        const sky::editor::PropertyObject *matched = nullptr;
        for (const auto &obj : objects) {
            if (obj.object == nullptr || obj.type == nullptr)
                continue;
            if (obj.category == "ParticleComponent" || obj.ownerTypeId == compTypeId ||
                (obj.type->info != nullptr && obj.type->info->name == "ParticleComponentData")) {
                matched = &obj;
                break;
            }
        }
        if (matched == nullptr)
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "ParticleComponent property object not exposed by SceneDocument");
        const auto memIt = matched->type->members.find(fieldName);
        if (memIt == matched->type->members.end())
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "ParticleComponent property not found: " + fieldName);
        sky::editor::PropertyDescriptor desc(matched->object, &memIt->second, fieldName,
                                             matched->category.empty() ? std::string("ParticleComponent") : matched->category,
                                             matched->ownerTypeId, compTypeId);
        if (!propSource->CanEditProperty(actorId, desc))
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "ParticleComponent." + fieldName + " is not editable");
        return RunAndPush(propSource->MakeEditCommand(actorId, desc, value), executed,
                          doc.GetLastError().empty() ? ("failed to set ParticleComponent." + fieldName) : doc.GetLastError());
    }

    struct ParticleAttachOptions {
        bool                                     spawnActor      = false;
        bool                                     enableSubSystem = true;
        Uuid                                     attachToActorUuid;
        Uuid                                     parentUuid;
        std::string                              actorName;
        bool                                     hasTranslation = false;
        bool                                     hasRotation    = false;
        bool                                     hasScale       = false;
        Vector3                                  translation    = VEC3_ZERO;
        Vector3                                  rotationEuler  = VEC3_ZERO;
        Vector3                                  scale          = VEC3_ONE;
        std::vector<std::pair<std::string, Any>> fieldOverrides;
    };

    McpStatus ParseParticleComponentFieldOverrides(const JsonValue &args, std::vector<std::pair<std::string, Any>> &outFields)
    {
        const auto parseBool = [&](const char *key) -> McpStatus {
            if (!args.HasMember(key))
                return McpStatus::Success();
            if (!args[key].IsBool())
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("'") + key + "' must be a boolean");
            outFields.emplace_back(key, Any(args[key].GetBool()));
            return McpStatus::Success();
        };
        for (const char *k : {"autoplay", "visible", "cameraRelative"}) {
            if (const auto st = parseBool(k); !st)
                return st;
        }
        if (args.HasMember("rateScale")) {
            if (!args["rateScale"].IsNumber() || !std::isfinite(args["rateScale"].GetDouble()) || args["rateScale"].GetDouble() < 0.0)
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'rateScale' must be a non-negative finite number");
            outFields.emplace_back("rateScale", Any(static_cast<float>(args["rateScale"].GetDouble())));
        }
        if (args.HasMember("budget")) {
            if (!args["budget"].IsUint())
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'budget' must be an unsigned integer");
            outFields.emplace_back("budget", Any(args["budget"].GetUint()));
        }
        if (args.HasMember("cameraOffset")) {
            Vector3 v;
            if (!TryParseVec3Array(args["cameraOffset"], v))
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'cameraOffset' must be a finite 3-number array");
            outFields.emplace_back("cameraOffset", Any(v));
        }
        if (args.HasMember("userParamOverrides")) {
            if (!args["userParamOverrides"].IsArray())
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'userParamOverrides' must be an array");
            std::vector<ParticleUserParamValue> overrides;
            for (const auto &entry : args["userParamOverrides"].GetArray()) {
                ParticleUserParamValue val;
                std::string            err;
                if (!ReadReflectedJson(ToJson(entry), val, err))
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid userParamOverrides entry: " + err);
                overrides.push_back(std::move(val));
            }
            outFields.emplace_back("userParamOverrides", Any(std::move(overrides)));
        }
        return McpStatus::Success();
    }

    McpStatus ParseParticleAttachOptions(const JsonValue &args, const std::string &displayPath, ParticleAttachOptions &out)
    {
        out                 = {};
        out.spawnActor      = args.HasMember("spawnActor") && args["spawnActor"].IsBool() && args["spawnActor"].GetBool();
        out.enableSubSystem = !args.HasMember("enableSubSystem") || !args["enableSubSystem"].IsBool() || args["enableSubSystem"].GetBool();
        if (args.HasMember("attachToActorUuid") && args["attachToActorUuid"].IsString() && args["attachToActorUuid"].GetStringLength() > 0) {
            out.attachToActorUuid = Uuid::CreateFromString(args["attachToActorUuid"].GetString());
            if (!static_cast<bool>(out.attachToActorUuid))
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'attachToActorUuid'");
        }
        if (out.spawnActor && static_cast<bool>(out.attachToActorUuid))
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "specify either 'spawnActor' or 'attachToActorUuid', not both");
        if (args.HasMember("parentUuid") && args["parentUuid"].IsString() && args["parentUuid"].GetStringLength() > 0) {
            out.parentUuid = Uuid::CreateFromString(args["parentUuid"].GetString());
            if (!static_cast<bool>(out.parentUuid))
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'parentUuid'");
        }
        if (args.HasMember("actorName") && args["actorName"].IsString() && args["actorName"].GetStringLength() > 0) {
            out.actorName = args["actorName"].GetString();
        } else {
            out.actorName = std::filesystem::path(displayPath).stem().string();
            if (out.actorName.empty())
                out.actorName = "ParticleSystem";
        }
        if (args.HasMember("translation")) {
            if (!TryParseVec3Array(args["translation"], out.translation))
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'translation' must be a finite 3-number array");
            out.hasTranslation = true;
        }
        if (args.HasMember("rotationEuler")) {
            if (!TryParseVec3Array(args["rotationEuler"], out.rotationEuler))
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'rotationEuler' must be a finite 3-number array");
            out.hasRotation = true;
        }
        if (args.HasMember("scale")) {
            if (!TryParseVec3Array(args["scale"], out.scale))
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'scale' must be a finite 3-number array");
            out.hasScale = true;
        }
        return ParseParticleComponentFieldOverrides(args, out.fieldOverrides);
    }

    McpStatus SpawnOrEditParticleActor(const EditableSceneContext  &ctx,
                                       const ParticleAttachOptions &opts,
                                       const Uuid                  &optionalEffectUuid,
                                       std::string                  undoLabel,
                                       Uuid                        &outActorUuid,
                                       bool                        &outSubSystemEnabled)
    {
        outActorUuid        = opts.attachToActorUuid;
        outSubSystemEnabled = false;
        const Uuid compId   = MakeComponentTypeId("ParticleComponent");

        if (ctx.services.beforeSceneEdit)
            ctx.services.beforeSceneEdit();

        std::vector<sky::editor::UndoCommandPtr> executed;
        const auto                               fail = [&](const McpStatus &st) -> McpStatus {
            RollbackCommands(executed);
            return st;
        };

        std::vector<std::pair<std::string, Any>> fields;
        if (static_cast<bool>(optionalEffectUuid))
            fields.emplace_back("effect", Any(optionalEffectUuid));
        for (const auto &kv : opts.fieldOverrides)
            fields.push_back(kv);

        if (ctx.UsesSceneDocumentCommands() && ctx.document->SupportsStructureCommands()) {
            auto *doc = ctx.document;
            if (opts.spawnActor) {
                sky::editor::SceneStructureRequest req;
                req.operation     = sky::editor::SceneStructureOperation::CREATE;
                req.parent        = opts.parentUuid;
                req.createdEntity = Uuid::Create();
                req.name          = opts.actorName;
                if (static_cast<bool>(opts.parentUuid)) {
                    if (auto *pActor = ctx.CurrentWorld()->GetActorByUuid(opts.parentUuid); pActor != nullptr)
                        req.parentIncarnation = pActor->GetIncarnation();
                }
                if (!doc->CanStructure(req)) {
                    return fail(McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                                 doc->GetLastError().empty() ? "scene document rejected spawning particle actor"
                                                                             : doc->GetLastError()));
                }
                if (const auto st = RunAndPush(doc->MakeStructureCommand(req), executed, "failed to create particle actor"); !st)
                    return fail(st);
                outActorUuid = req.createdEntity;
            }
            if (opts.hasTranslation || opts.hasRotation || opts.hasScale) {
                sky::editor::SceneTransformState trState;
                if (!doc->ReadTransform(outActorUuid, trState))
                    return fail(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "actor transform state unavailable"));
                Transform after = trState.local;
                if (opts.hasTranslation)
                    after.translation = opts.translation;
                if (opts.hasRotation)
                    after.rotation.FromEulerYZX(opts.rotationEuler);
                if (opts.hasScale)
                    after.scale = opts.scale;
                if (const auto st = RunAndPush(doc->MakeTransformCommand(trState, after), executed, "failed to set actor transform"); !st)
                    return fail(st);
            }
            if (opts.enableSubSystem) {
                bool enabled = false;
                if (doc->IsSubSystemEnabled("Particle", enabled) && enabled) {
                    outSubSystemEnabled = true;
                } else if (WorldSubSystemRegistry::Get().IsRegistered(Name("Particle"))) {
                    if (const auto st = RunAndPush(doc->MakeSubSystemEnabledCommand("Particle", true), executed,
                                                   "failed to enable Particle subsystem");
                        !st)
                        return fail(st);
                    outSubSystemEnabled = true;
                }
            }
            auto *world = ctx.CurrentWorld();
            auto *actor = world != nullptr ? world->GetActorByUuid(outActorUuid) : nullptr;
            if (actor == nullptr)
                return fail(McpStatus::Error(McpErrorCode::NOT_FOUND, "target actor not found"));
            if (!actor->HasComponent(compId)) {
                sky::editor::SceneComponentRequest compReq;
                compReq.operation     = sky::editor::SceneComponentOperation::ADD;
                compReq.entity        = outActorUuid;
                compReq.incarnation   = actor->GetIncarnation();
                compReq.componentType = compId;
                compReq.revision      = doc->GetEditRevision();
                if (!doc->CanComponent(compReq)) {
                    return fail(McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                                 doc->GetLastError().empty() ? "scene document rejected adding ParticleComponent"
                                                                             : doc->GetLastError()));
                }
                if (const auto st = RunAndPush(doc->MakeComponentCommand(compReq), executed, "failed to add ParticleComponent"); !st)
                    return fail(st);
            }
            for (const auto &[fieldName, value] : fields) {
                if (const auto st = ApplyParticleFieldOnSceneDocument(*doc, outActorUuid, compId, fieldName, value, executed); !st)
                    return fail(st);
            }
        } else {
            auto *world = ctx.CurrentWorld();
            if (world == nullptr)
                return fail(McpStatus::Error(McpErrorCode::CONFLICT_STATE, "active world unavailable"));
            if (opts.spawnActor) {
                auto  newActor = std::make_unique<Actor>(Uuid::Create());
                newActor->SetName(opts.actorName);
                auto *trans = newActor->AddComponent<TransformComponent>();
                if (trans != nullptr && (opts.hasTranslation || opts.hasRotation || opts.hasScale)) {
                    Transform tr = trans->GetLocalTransform();
                    if (opts.hasTranslation)
                        tr.translation = opts.translation;
                    if (opts.hasRotation)
                        tr.rotation.FromEulerYZX(opts.rotationEuler);
                    if (opts.hasScale)
                        tr.scale = opts.scale;
                    trans->SetLocalTransform(tr);
                }
                outActorUuid = newActor->GetUuid();
                if (const auto st = RunAndPush(
                        std::make_unique<DirectSpawnActorCommand>(world->GetRuntimeId(), std::move(newActor), opts.parentUuid), executed,
                        "failed to spawn particle actor");
                    !st)
                    return fail(st);
            }
            auto *actor = world->GetActorByUuid(outActorUuid);
            if (actor == nullptr)
                return fail(McpStatus::Error(McpErrorCode::NOT_FOUND, "target actor not found"));
            if (!opts.spawnActor && (opts.hasTranslation || opts.hasRotation || opts.hasScale)) {
                auto *trans = actor->GetComponent<TransformComponent>();
                if (trans == nullptr)
                    return fail(McpStatus::Error(McpErrorCode::CONFLICT_STATE, "target actor lacks TransformComponent"));
                const Transform before = trans->GetLocalTransform();
                Transform       after  = before;
                if (opts.hasTranslation)
                    after.translation = opts.translation;
                if (opts.hasRotation)
                    after.rotation.FromEulerYZX(opts.rotationEuler);
                if (opts.hasScale)
                    after.scale = opts.scale;
                if (const auto st = RunAndPush(std::make_unique<DirectSetTransformCommand>(world->GetRuntimeId(), outActorUuid, before, after),
                                               executed, "failed to set actor transform");
                    !st)
                    return fail(st);
            }
            if (!actor->HasComponent(compId)) {
                if (const auto st = RunAndPush(std::make_unique<DirectAttachComponentCommand>(world->GetRuntimeId(), outActorUuid, compId),
                                               executed, "failed to attach ParticleComponent");
                    !st)
                    return fail(st);
            }
            auto *comp = actor->GetComponent(compId);
            if (comp == nullptr)
                return fail(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "ParticleComponent missing after attach"));
            for (const auto &[fieldName, value] : fields) {
                Any         oldVal;
                const auto *dt   = comp->GetPersistentDataType();
                const auto *node = dt ? GetTypeNode(dt->registeredId) : nullptr;
                if (node != nullptr && comp->GetPersistentData() != nullptr) {
                    if (const auto mIt = node->members.find(fieldName); mIt != node->members.end() && mIt->second.getterConstFn)
                        oldVal = mIt->second.getterConstFn(comp->GetPersistentData());
                }
                if (const auto st = RunAndPush(std::make_unique<DirectSetPersistentFieldCommand>(world->GetRuntimeId(), outActorUuid, compId,
                                                                                                 fieldName, std::move(oldVal), value),
                                               executed, "failed to set ParticleComponent." + fieldName);
                    !st)
                    return fail(st);
            }
            outSubSystemEnabled = world->GetSubSystem(Name("Particle")) != nullptr;
        }

        if (!executed.empty()) {
            auto batch = std::make_unique<PreExecutedBatchCommand>(std::move(undoLabel), std::move(executed));
            (void)sky::editor::EditorCore::GetCommandService().Execute(std::move(batch));
        }
        if (ctx.document != nullptr)
            ctx.document->MarkDirty();
        if (ctx.services.afterSceneEdit)
            ctx.services.afterSceneEdit(true);
        return McpStatus::Success();
    }

    McpStatus SaveCompiledParticleSystem(const std::string        &displayPath,
                                         const Uuid               &expectedOwner,
                                         const ParticleSystemDesc &system,
                                         bool                      cookFlag,
                                         ParticleCompileResult    &outCompiled,
                                         Uuid                     &outSavedUuid,
                                         bool                     &outCookQueued)
    {
        if (const auto cSt = ValidateAndCompileSystem(system, outCompiled); !cSt)
            return cSt;
        std::string canonical, serErr;
        if (!WriteParticleSystemJson(system, canonical, serErr))
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to serialize .particle system: " + serErr);
        auto *mutSvc = sky::editor::AssetMutationService::Get();
        if (mutSvc == nullptr)
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable");
        const auto saveSt = mutSvc->SaveGeneratedSource(displayPath, expectedOwner, canonical, outSavedUuid);
        if (!static_cast<bool>(saveSt) || !static_cast<bool>(outSavedUuid) ||
            (static_cast<bool>(expectedOwner) && outSavedUuid != expectedOwner)) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                    saveSt.message.empty() ? "failed to save .particle source" : saveSt.message);
        }
        outCookQueued = false;
        if (cookFlag) {
            if (auto *cookSvc = sky::editor::AssetCookService::Get(); cookSvc != nullptr) {
                cookSvc->RequestCook(outSavedUuid);
                outCookQueued = true;
            }
        }
        return McpStatus::Success();
    }

    McpStatus ParseEmitterEntry(const JsonValue &entry, ParticleEmitterDesc &outEmitter)
    {
        if (!entry.IsObject())
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "emitter entry must be a JSON object");
        if (entry.HasMember("preset")) {
            if (!entry["preset"].IsString())
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'preset' must be a string");
            ParticlePresetKind preset = ParticlePresetKind::SPARKS;
            if (!ParticleStringToEnum(entry["preset"].GetString(), preset))
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("unknown preset: ") + entry["preset"].GetString());
            Name emName;
            if (entry.HasMember("name")) {
                if (!entry["name"].IsString() || entry["name"].GetStringLength() == 0)
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'name' must be a non-empty string");
                emName = Name(entry["name"].GetString());
            }
            outEmitter = MakeParticleEmitterPreset(preset, emName);
            if (entry.HasMember("simTarget")) {
                if (!entry["simTarget"].IsString() || !ParticleStringToEnum(entry["simTarget"].GetString(), outEmitter.simTarget))
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'simTarget'");
            }
            if (entry.HasMember("simSpace")) {
                if (!entry["simSpace"].IsString() || !ParticleStringToEnum(entry["simSpace"].GetString(), outEmitter.simSpace))
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'simSpace'");
            }
            if (entry.HasMember("capacity")) {
                if (!entry["capacity"].IsUint())
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'capacity' must be an unsigned integer");
                outEmitter.capacity = entry["capacity"].GetUint();
            }
            if (entry.HasMember("enabled")) {
                if (!entry["enabled"].IsBool())
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'enabled' must be a boolean");
                outEmitter.enabled = entry["enabled"].GetBool();
            }
            if (entry.HasMember("subEmitters")) {
                if (!entry["subEmitters"].IsArray())
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'subEmitters' must be an array");
                std::string err;
                outEmitter.subEmitters.clear();
                for (const auto &rVal : entry["subEmitters"].GetArray()) {
                    ParticleSubEmitterRule rule;
                    if (!ReadReflectedJson(ToJson(rVal), rule, err))
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid subEmitter rule: " + err);
                    outEmitter.subEmitters.push_back(std::move(rule));
                }
            }
            return McpStatus::Success();
        }
        std::string err;
        if (!ReadReflectedJson(ToJson(entry), outEmitter, err))
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid emitter JSON: " + err);
        return McpStatus::Success();
    }

    McpStatus ApplyStageActions(ParticleEmitterDesc &emitter, ParticleStage stage, const JsonValue &actions)
    {
        if (!actions.IsArray())
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "stage 'ops' must be an array");

        const auto findOpIndex = [&](const std::vector<ParticleStageOpNode> &vec, const JsonValue &act) -> int {
            if (act.HasMember("index") && act["index"].IsInt())
                return act["index"].GetInt();
            if (act.HasMember("name") && act["name"].IsString()) {
                const std::string_view target(act["name"].GetString(), act["name"].GetStringLength());
                for (size_t i = 0; i < vec.size(); ++i) {
                    if (vec[i].name.GetStr() == target)
                        return static_cast<int>(i);
                }
            }
            return -1;
        };

        const auto findRendererIndex = [&](const std::vector<ParticleRendererNode> &vec, const JsonValue &act) -> int {
            if (act.HasMember("index") && act["index"].IsInt())
                return act["index"].GetInt();
            if (act.HasMember("name") && act["name"].IsString()) {
                const std::string_view target(act["name"].GetString(), act["name"].GetStringLength());
                for (size_t i = 0; i < vec.size(); ++i) {
                    if (vec[i].name.GetStr() == target)
                        return static_cast<int>(i);
                }
            }
            return -1;
        };

        for (const auto &act : actions.GetArray()) {
            if (!act.IsObject() || !act.HasMember("action") || !act["action"].IsString())
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "stage action requires string 'action'");
            const std::string_view kind(act["action"].GetString(), act["action"].GetStringLength());

            if (stage == ParticleStage::RENDER) {
                auto &vec = emitter.renderers;
                if (kind == "add") {
                    ParticleRendererNode node;
                    if (act.HasMember("node") && act["node"].IsObject()) {
                        std::string err;
                        if (!ReadReflectedJson(ToJson(act["node"]), node, err))
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, err);
                    } else {
                        if (!act.HasMember("type") || !act["type"].IsString())
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "renderer 'add' requires string 'type'");
                        const auto *entry = ParticleOpCatalog::Get()->FindRendererByTypeName(act["type"].GetString());
                        if (!entry)
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST,
                                                    std::string("unknown renderer type: ") + act["type"].GetString());
                        node.payload = entry->makeDefault();
                        node.enabled = !act.HasMember("enabled") || !act["enabled"].IsBool() || act["enabled"].GetBool();
                        if (act.HasMember("name") && act["name"].IsString())
                            node.name = Name(act["name"].GetString());
                        if (act.HasMember("params") && act["params"].IsObject()) {
                            std::string err;
                            if (!PatchParticleRendererNodeJson(node, ToJson(act["params"]), err))
                                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, err);
                        }
                    }
                    if (act.HasMember("index") && act["index"].IsUint() && act["index"].GetUint() <= vec.size())
                        vec.insert(vec.begin() + act["index"].GetUint(), std::move(node));
                    else
                        vec.push_back(std::move(node));
                } else if (kind == "patch") {
                    const int idx = findRendererIndex(vec, act);
                    if (idx < 0 || idx >= static_cast<int>(vec.size()))
                        return McpStatus::Error(McpErrorCode::NOT_FOUND, "target renderer not found for patch");
                    auto &node = vec[idx];
                    if (act.HasMember("newName") && act["newName"].IsString())
                        node.name = Name(act["newName"].GetString());
                    if (act.HasMember("enabled") && act["enabled"].IsBool())
                        node.enabled = act["enabled"].GetBool();
                    if (act.HasMember("params") && act["params"].IsObject()) {
                        std::string err;
                        if (!PatchParticleRendererNodeJson(node, ToJson(act["params"]), err))
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, err);
                    }
                } else if (kind == "duplicate") {
                    const int idx = findRendererIndex(vec, act);
                    if (idx < 0 || idx >= static_cast<int>(vec.size()))
                        return McpStatus::Error(McpErrorCode::NOT_FOUND, "target renderer not found for duplicate");
                    ParticleRendererNode copy = vec[idx];
                    if (act.HasMember("newName") && act["newName"].IsString())
                        copy.name = Name(act["newName"].GetString());
                    vec.insert(vec.begin() + idx + 1, std::move(copy));
                } else if (kind == "remove") {
                    const int idx = findRendererIndex(vec, act);
                    if (idx < 0 || idx >= static_cast<int>(vec.size()))
                        return McpStatus::Error(McpErrorCode::NOT_FOUND, "target renderer not found for remove");
                    vec.erase(vec.begin() + idx);
                } else if (kind == "reorder") {
                    if (!act.HasMember("fromIndex") || !act.HasMember("toIndex") || !act["fromIndex"].IsUint() || !act["toIndex"].IsUint())
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "reorder requires uint 'fromIndex' and 'toIndex'");
                    const size_t from = act["fromIndex"].GetUint();
                    const size_t to   = act["toIndex"].GetUint();
                    if (from >= vec.size() || to >= vec.size())
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "reorder index out of bounds");
                    auto item = std::move(vec[from]);
                    vec.erase(vec.begin() + from);
                    vec.insert(vec.begin() + to, std::move(item));
                } else if (kind == "replaceStage") {
                    if (!act.HasMember("nodes") || !act["nodes"].IsArray())
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "replaceStage requires array 'nodes'");
                    std::vector<ParticleRendererNode> replaced;
                    for (const auto &nVal : act["nodes"].GetArray()) {
                        ParticleRendererNode n;
                        std::string          err;
                        if (!ReadReflectedJson(ToJson(nVal), n, err))
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, err);
                        replaced.push_back(std::move(n));
                    }
                    vec = std::move(replaced);
                } else {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown stage action: " + std::string(kind));
                }
            } else {
                auto *vec = StageOpVec(emitter, stage);
                if (!vec)
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid particle stage");
                if (kind == "add") {
                    ParticleStageOpNode node;
                    if (act.HasMember("node") && act["node"].IsObject()) {
                        std::string err;
                        if (!ReadReflectedJson(ToJson(act["node"]), node, err))
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, err);
                    } else {
                        if (!act.HasMember("type") || !act["type"].IsString())
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "stage op 'add' requires string 'type'");
                        const auto *entry = ParticleOpCatalog::Get()->FindOpByTypeName(act["type"].GetString());
                        if (!entry)
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("unknown op type: ") + act["type"].GetString());
                        if (entry->stage != stage)
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST,
                                                    std::string("op '") + act["type"].GetString() + "' does not belong to stage");
                        node.payload = entry->makeDefault();
                        node.enabled = !act.HasMember("enabled") || !act["enabled"].IsBool() || act["enabled"].GetBool();
                        if (act.HasMember("name") && act["name"].IsString())
                            node.name = Name(act["name"].GetString());
                        if (act.HasMember("params") && act["params"].IsObject()) {
                            std::string err;
                            if (!PatchParticleOpNodeJson(node, ToJson(act["params"]), err))
                                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, err);
                        }
                    }
                    if (GetOpStage(GetOpCode(node.payload)) != stage)
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "op payload does not match target stage");
                    if (act.HasMember("index") && act["index"].IsUint() && act["index"].GetUint() <= vec->size())
                        vec->insert(vec->begin() + act["index"].GetUint(), std::move(node));
                    else
                        vec->push_back(std::move(node));
                } else if (kind == "patch") {
                    const int idx = findOpIndex(*vec, act);
                    if (idx < 0 || idx >= static_cast<int>(vec->size()))
                        return McpStatus::Error(McpErrorCode::NOT_FOUND, "target stage op not found for patch");
                    auto &node = (*vec)[idx];
                    if (act.HasMember("newName") && act["newName"].IsString())
                        node.name = Name(act["newName"].GetString());
                    if (act.HasMember("enabled") && act["enabled"].IsBool())
                        node.enabled = act["enabled"].GetBool();
                    if (act.HasMember("params") && act["params"].IsObject()) {
                        std::string err;
                        if (!PatchParticleOpNodeJson(node, ToJson(act["params"]), err))
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, err);
                    }
                } else if (kind == "duplicate") {
                    const int idx = findOpIndex(*vec, act);
                    if (idx < 0 || idx >= static_cast<int>(vec->size()))
                        return McpStatus::Error(McpErrorCode::NOT_FOUND, "target stage op not found for duplicate");
                    ParticleStageOpNode copy = (*vec)[idx];
                    if (act.HasMember("newName") && act["newName"].IsString())
                        copy.name = Name(act["newName"].GetString());
                    vec->insert(vec->begin() + idx + 1, std::move(copy));
                } else if (kind == "remove") {
                    const int idx = findOpIndex(*vec, act);
                    if (idx < 0 || idx >= static_cast<int>(vec->size()))
                        return McpStatus::Error(McpErrorCode::NOT_FOUND, "target stage op not found for remove");
                    vec->erase(vec->begin() + idx);
                } else if (kind == "reorder") {
                    if (!act.HasMember("fromIndex") || !act.HasMember("toIndex") || !act["fromIndex"].IsUint() || !act["toIndex"].IsUint())
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "reorder requires uint 'fromIndex' and 'toIndex'");
                    const size_t from = act["fromIndex"].GetUint();
                    const size_t to   = act["toIndex"].GetUint();
                    if (from >= vec->size() || to >= vec->size())
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "reorder index out of bounds");
                    auto item = std::move((*vec)[from]);
                    vec->erase(vec->begin() + from);
                    vec->insert(vec->begin() + to, std::move(item));
                } else if (kind == "replaceStage") {
                    if (!act.HasMember("nodes") || !act["nodes"].IsArray())
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "replaceStage requires array 'nodes'");
                    std::vector<ParticleStageOpNode> replaced;
                    for (const auto &nVal : act["nodes"].GetArray()) {
                        ParticleStageOpNode n;
                        std::string         err;
                        if (!ReadReflectedJson(ToJson(nVal), n, err))
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, err);
                        if (GetOpStage(GetOpCode(n.payload)) != stage)
                            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "op payload does not match target stage");
                        replaced.push_back(std::move(n));
                    }
                    *vec = std::move(replaced);
                } else {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown stage action: " + std::string(kind));
                }
            }
        }
        return McpStatus::Success();
    }

    McpStatus BuildSystemInspectJson(const sky::editor::EditorAssetItem &item,
                                     std::string_view                    optionalEmitterName,
                                     std::string                        &outJson)
    {
        std::string text;
        if (const auto st = ReadSourceTextByUuid(item.uuid, text); !st)
            return st;
        ParticleSystemDesc sys;
        std::string        parseErr;
        if (!ParseParticleSystemJson(text, sys, parseErr))
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "invalid .particle source: " + parseErr);
        const auto compiled = CompileParticleSystem(sys);

        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        AddStr(doc, "uuid", item.uuid.ToString(), alloc);
        AddStr(doc, "path", item.path, alloc);
        AddStr(doc, "cookState", CookStateToString(item.state), alloc);
        doc.AddMember("writable", item.writable, alloc);

        if (!optionalEmitterName.empty()) {
            size_t foundIdx = sys.emitters.size();
            for (size_t i = 0; i < sys.emitters.size(); ++i) {
                if (sys.emitters[i].name.GetStr() == optionalEmitterName) {
                    foundIdx = i;
                    break;
                }
            }
            if (foundIdx >= sys.emitters.size())
                return McpStatus::Error(McpErrorCode::NOT_FOUND, "emitter not found: " + std::string(optionalEmitterName));
            std::string emText, serErr;
            if (!WriteReflectedJson(sys.emitters[foundIdx], emText, serErr))
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, serErr);
            JsonValue emVal;
            if (!ParseJsonInto(emText, emVal, alloc))
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to parse reflected emitter JSON");
            doc.AddMember("emitter", emVal, alloc);
            const CompiledEmitterProgram *prog =
                (compiled.succeeded && foundIdx < compiled.system.emitters.size()) ? &compiled.system.emitters[foundIdx] : nullptr;
            doc.AddMember("summary", BuildEmitterSummaryJson(sys.emitters[foundIdx], prog, alloc), alloc);
            doc.AddMember("diagnostics", BuildDiagnosticsJson(compiled, alloc), alloc);
        } else {
            std::string sysText, serErr;
            if (!WriteParticleSystemJson(sys, sysText, serErr))
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, serErr);
            JsonValue sysVal;
            if (!ParseJsonInto(sysText, sysVal, alloc))
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to parse reflected system JSON");
            doc.AddMember("system", sysVal, alloc);
            doc.AddMember("compiled", BuildCompiledSummaryJson(sys, compiled, alloc), alloc);
        }
        outJson = ToJson(doc);
        return McpStatus::Success();
    }

} // namespace

    std::string_view ParticleMcpProvider::GetProviderId() const
    {
        return "particle";
    }

    bool ParticleMcpProvider::Register(McpRegistry &reg)
    {
        const std::string_view owner = GetProviderId();
        bool                   ok    = true;

        // ---- Resource 1: sky://particle/schema ----
        {
            McpResourceDesc desc;
            desc.uri         = "sky://particle/schema";
            desc.name        = "Particle System Reflection Schema";
            desc.description = "Reflection-generated JSON Schema for ParticleState attributes, all 5-stage ops, renderers, presets, GPU capabilities, and limits.";
            desc.mimeType    = "application/json";

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) -> McpResourceResult {
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("schemaVersion", 1u, alloc);

                const McpSchemaOptions opts{};
                const auto addTypeSchema = [&](JsonValue &parent, const char *key, const TypeNode *node) {
                    if (!node)
                        return;
                    std::string sJson;
                    if (McpSchemaBuilder::BuildTypeSchemaJson(*node, sJson, opts)) {
                        JsonValue parsed;
                        if (ParseJsonInto(sJson, parsed, alloc)) {
                            JsonValue k(key, alloc);
                            parent.AddMember(k, parsed, alloc);
                        }
                    }
                };

                addTypeSchema(doc, "particleAttributes", GetTypeNode(TypeInfo<ParticleState>::RegisteredId()));
                addTypeSchema(doc, "systemSettings", GetTypeNode(TypeInfo<ParticleSystemSettings>::RegisteredId()));
                addTypeSchema(doc, "userParameter", GetTypeNode(TypeInfo<ParticleUserParamDesc>::RegisteredId()));
                addTypeSchema(doc, "subEmitterRule", GetTypeNode(TypeInfo<ParticleSubEmitterRule>::RegisteredId()));
                if (const auto *compNode = SerializationContext::Get()->FindType("ParticleComponentData"))
                    addTypeSchema(doc, "component", compNode);

                JsonValue stages(rapidjson::kObjectType);
                JsonValue emInit(rapidjson::kArrayType), emUpdate(rapidjson::kArrayType), pSpawn(rapidjson::kArrayType),
                    sUpdate(rapidjson::kArrayType), renderers(rapidjson::kArrayType);

                const auto *catalog = ParticleOpCatalog::Get();
                if (catalog) {
                    for (const auto &entry : catalog->AllOps()) {
                        const auto *tNode = GetTypeNode(entry.typeId);
                        if (!tNode || !tNode->info)
                            continue;
                        JsonValue opObj(rapidjson::kObjectType);
                        AddStr(opObj, "type", tNode->info->name, alloc);
                        AddStr(opObj, "opCode", ParticleEnumToString(entry.code), alloc);
                        opObj.AddMember("gpuSupported", entry.gpuSupported, alloc);
                        addTypeSchema(opObj, "schema", tNode);
                        switch (entry.stage) {
                        case ParticleStage::EMITTER_INIT:   emInit.PushBack(opObj, alloc); break;
                        case ParticleStage::EMITTER_UPDATE: emUpdate.PushBack(opObj, alloc); break;
                        case ParticleStage::PARTICLE_SPAWN: pSpawn.PushBack(opObj, alloc); break;
                        case ParticleStage::SOLVER_UPDATE:  sUpdate.PushBack(opObj, alloc); break;
                        default: break;
                        }
                    }
                    for (const auto &entry : catalog->AllRenderers()) {
                        const auto *tNode = GetTypeNode(entry.typeId);
                        if (!tNode || !tNode->info)
                            continue;
                        JsonValue rObj(rapidjson::kObjectType);
                        AddStr(rObj, "type", tNode->info->name, alloc);
                        AddStr(rObj, "rendererType", ParticleEnumToString(entry.type), alloc);
                        addTypeSchema(rObj, "schema", tNode);
                        renderers.PushBack(rObj, alloc);
                    }
                }
                stages.AddMember("emitterInit", emInit, alloc);
                stages.AddMember("emitterUpdate", emUpdate, alloc);
                stages.AddMember("particleSpawn", pSpawn, alloc);
                stages.AddMember("solverUpdate", sUpdate, alloc);
                stages.AddMember("renderers", renderers, alloc);
                doc.AddMember("stages", stages, alloc);

                JsonValue presets(rapidjson::kArrayType);
                for (uint32_t i = 0u; i < static_cast<uint32_t>(ParticlePresetKind::END); ++i) {
                    const auto label = ParticleEnumToString(static_cast<ParticlePresetKind>(i));
                    presets.PushBack(JsonValue(NonNullData(label), static_cast<rapidjson::SizeType>(label.size()), alloc), alloc);
                }
                doc.AddMember("presets", presets, alloc);

                ParticleGpuCapabilities caps{};
                if (const auto *prov = Interface<IParticleGpuCapabilityProvider>::Get()->GetApi())
                    caps = prov->GetCapabilities();
                JsonValue capObj(rapidjson::kObjectType);
                capObj.AddMember("compute", caps.compute, alloc);
                capObj.AddMember("indirectDraw", caps.indirectDraw, alloc);
                capObj.AddMember("indirectDispatch", caps.indirectDispatch, alloc);
                capObj.AddMember("storageBuffers", caps.storageBuffers, alloc);
                capObj.AddMember("supportsGpuParticles", caps.SupportsGpuParticles(), alloc);
                doc.AddMember("gpuCapabilities", capObj, alloc);

                JsonValue limits(rapidjson::kObjectType);
                limits.AddMember("maxCapacity", MAX_PARTICLE_CAPACITY, alloc);
                limits.AddMember("maxEmitters", MAX_PARTICLE_EMITTERS, alloc);
                limits.AddMember("maxOpsPerStage", MAX_PARTICLE_OPS_PER_STAGE, alloc);
                limits.AddMember("maxOpsPerEmitter", MAX_PARTICLE_OPS_PER_EMITTER, alloc);
                limits.AddMember("maxRenderers", MAX_PARTICLE_RENDERERS, alloc);
                limits.AddMember("maxSubEmitters", MAX_PARTICLE_SUB_EMITTERS, alloc);
                limits.AddMember("maxUserParameters", MAX_PARTICLE_USER_PARAMETERS, alloc);
                limits.AddMember("interactiveTotalCapacity", kMaxInteractiveTotalCapacity, alloc);
                doc.AddMember("limits", limits, alloc);

                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // ---- Resource 2: sky://particle/systems ----
        {
            McpResourceDesc desc;
            desc.uri         = "sky://particle/systems";
            desc.name        = "Particle Systems Catalog";
            desc.description = "All .particle systems registered in the editor asset catalog with emitter summaries.";
            desc.mimeType    = "application/json";

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) -> McpResourceResult {
                auto *catalog = sky::editor::EditorAssetCatalog::Get();
                if (catalog == nullptr)
                    return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "EditorAssetCatalog unavailable"));
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                JsonValue           arr(rapidjson::kArrayType);
                for (const auto &item : catalog->Gather("")) {
                    if (item.type != "ParticleEffect" && !EndsWithCaseInsensitive(item.path, ".particle"))
                        continue;
                    JsonValue entry(rapidjson::kObjectType);
                    AddStr(entry, "uuid", item.uuid.ToString(), alloc);
                    AddStr(entry, "path", item.path, alloc);
                    AddStr(entry, "cookState", CookStateToString(item.state), alloc);
                    entry.AddMember("writable", item.writable, alloc);
                    std::string text;
                    if (ReadSourceTextByUuid(item.uuid, text)) {
                        ParticleSystemDesc sys;
                        std::string        err;
                        if (ParseParticleSystemJson(text, sys, err)) {
                            entry.AddMember("emitterCount", static_cast<uint64_t>(sys.emitters.size()), alloc);
                            entry.AddMember("totalCapacity", ComputeTotalCapacity(sys), alloc);
                            JsonValue ems(rapidjson::kArrayType);
                            for (const auto &em : sys.emitters)
                                ems.PushBack(BuildEmitterSummaryJson(em, nullptr, alloc), alloc);
                            entry.AddMember("emitters", ems, alloc);
                        }
                    }
                    arr.PushBack(entry, alloc);
                }
                doc.AddMember("count", static_cast<uint64_t>(arr.Size()), alloc);
                doc.AddMember("systems", arr, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // ---- Resource 3: sky://particle/system/{assetUuid} ----
        {
            McpResourceDesc desc;
            desc.uri         = "sky://particle/system/{assetUuid}";
            desc.name        = "Particle System Detail";
            desc.description = "Full 5-stage reflected JSON and compiled stats for a Particle System asset.";
            desc.mimeType    = "application/json";
            desc.isTemplate  = true;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) -> McpResourceResult {
                const auto it = req.pathParams.find("assetUuid");
                if (it == req.pathParams.end() || it->second.empty())
                    return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing assetUuid"));
                auto *catalog = sky::editor::EditorAssetCatalog::Get();
                if (!catalog)
                    return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "EditorAssetCatalog unavailable"));
                sky::editor::EditorAssetItem item;
                if (!catalog->Find(Uuid::CreateFromString(it->second), item))
                    return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::NOT_FOUND, "particle system not found"));
                std::string json;
                if (const auto st = BuildSystemInspectJson(item, {}, json); !st)
                    return McpResourceResult::FromError(req.uri, st);
                return McpResourceResult::Ok(req.uri, std::move(json));
            }) && ok;
        }

        // ---- Resource 4: sky://particle/system/{assetUuid}/emitter/{emitterName} ----
        {
            McpResourceDesc desc;
            desc.uri         = "sky://particle/system/{assetUuid}/emitter/{emitterName}";
            desc.name        = "Particle Emitter Detail";
            desc.description = "Focused 5-stage reflected JSON and compiled stats for one named emitter in a Particle System.";
            desc.mimeType    = "application/json";
            desc.isTemplate  = true;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) -> McpResourceResult {
                const auto idIt = req.pathParams.find("assetUuid");
                const auto emIt = req.pathParams.find("emitterName");
                if (idIt == req.pathParams.end() || emIt == req.pathParams.end())
                    return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing path parameters"));
                auto *catalog = sky::editor::EditorAssetCatalog::Get();
                if (!catalog)
                    return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "EditorAssetCatalog unavailable"));
                sky::editor::EditorAssetItem item;
                if (!catalog->Find(Uuid::CreateFromString(idIt->second), item))
                    return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::NOT_FOUND, "particle system not found"));
                std::string json;
                if (const auto st = BuildSystemInspectJson(item, emIt->second, json); !st)
                    return McpResourceResult::FromError(req.uri, st);
                return McpResourceResult::Ok(req.uri, std::move(json));
            }) && ok;
        }

        // ---- Resource 5: sky://particle/runtime/world ----
        {
            McpResourceDesc desc;
            desc.uri         = "sky://particle/runtime/world";
            desc.name        = "Particle Runtime World Telemetry";
            desc.description = "Live per-actor, per-emitter simulation state, CPU/GPU target, fallback reason, and active counts.";
            desc.mimeType    = "application/json";

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) -> McpResourceResult {
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                World              *world = ResolveActiveWorldForRead();
                JsonValue           arr(rapidjson::kArrayType);
                if (world != nullptr) {
                    AddStr(doc, "worldRuntimeId", world->GetRuntimeId().ToString(), alloc);
                    const auto telemetry = ParticleRuntimeTelemetryRegistry::Get()->CollectForWorld(world->GetRuntimeId());
                    for (const auto &inst : telemetry) {
                        std::string instJson, serErr;
                        if (WriteReflectedJson(inst, instJson, serErr)) {
                            JsonValue parsed;
                            if (ParseJsonInto(instJson, parsed, alloc))
                                arr.PushBack(parsed, alloc);
                        }
                    }
                }
                doc.AddMember("instanceCount", static_cast<uint64_t>(arr.Size()), alloc);
                doc.AddMember("instances", arr, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // ---- Tool 1: particle_system_inspect (READ_ONLY) ----
        {
            McpToolDesc desc;
            desc.name        = "particle_system_inspect";
            desc.description = "Inspect a .particle multi-emitter system (or a single named emitter) with compiled GPU metrics and diagnostics.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"assetUuid":{"type":"string"},"path":{"type":"string"},"emitterName":{"type":"string"}}})";
            desc.requiredTier   = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint   = true;
            desc.idempotentHint = true;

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
                std::string emitterName;
                if (args.HasMember("emitterName") && args["emitterName"].IsString())
                    emitterName = args["emitterName"].GetString();
                std::string json;
                if (const auto st = BuildSystemInspectJson(item, emitterName, json); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                done(McpToolResult::OkJson(std::move(json)));
            }) && ok;
        }

        // ---- Tool 2: particle_system_create (EDITOR_SAFE) ----
        {
            McpToolDesc desc;
            desc.name = "particle_system_create";
            desc.description =
                "Create a multi-emitter 5-stage .particle system from presets, emitter specs, or full system JSON, cook it, and optionally spawn/attach in scene.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"path":{"type":"string"},"preset":{"type":"string"},"emitterPresets":{"type":"array"},"emitters":{"type":"array"},"system":{"type":"object"},"settings":{"type":"object"},"userParameters":{"type":"array"},"overwrite":{"type":"boolean","default":true},"cook":{"type":"boolean","default":true},"spawnActor":{"type":"boolean","default":false},"attachToActorUuid":{"type":"string"},"actorName":{"type":"string"},"parentUuid":{"type":"string"},"translation":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"rotationEuler":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"scale":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}},"required":["path"]})";
            desc.requiredTier   = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint   = false;
            desc.idempotentHint = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("path") || !args["path"].IsString() ||
                    args["path"].GetStringLength() == 0) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected non-empty string 'path'")));
                    return;
                }
                std::string displayPath = args["path"].GetString();
                if (!EndsWithCaseInsensitive(displayPath, ".particle"))
                    displayPath += ".particle";

                bool overwrite = true, cookFlag = true;
                if (!ParseOptionalBool(args, "overwrite", true, overwrite) || !ParseOptionalBool(args, "cook", true, cookFlag)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'overwrite' and 'cook' must be booleans")));
                    return;
                }

                ParticleSystemDesc sys;
                if (args.HasMember("system") && args["system"].IsObject()) {
                    std::string err;
                    if (!ParseParticleSystemJson(ToJson(args["system"]), sys, err)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err)));
                        return;
                    }
                } else {
                    if (args.HasMember("settings") && args["settings"].IsObject()) {
                        std::string err;
                        if (!PatchReflectedJson(sys.settings, ToJson(args["settings"]), err)) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err)));
                            return;
                        }
                    }
                    if (args.HasMember("userParameters") && args["userParameters"].IsArray()) {
                        for (const auto &up : args["userParameters"].GetArray()) {
                            ParticleUserParamDesc d;
                            std::string           err;
                            if (!ReadReflectedJson(ToJson(up), d, err)) {
                                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err)));
                                return;
                            }
                            sys.userParameters.push_back(std::move(d));
                        }
                    }
                    if (args.HasMember("emitters") && args["emitters"].IsArray()) {
                        for (const auto &eVal : args["emitters"].GetArray()) {
                            ParticleEmitterDesc em;
                            if (const auto st = ParseEmitterEntry(eVal, em); !st) {
                                done(McpToolResult::FromError(st));
                                return;
                            }
                            sys.emitters.push_back(std::move(em));
                        }
                    }
                    if (args.HasMember("emitterPresets") && args["emitterPresets"].IsArray()) {
                        for (const auto &pVal : args["emitterPresets"].GetArray()) {
                            ParticleEmitterDesc em;
                            if (pVal.IsString()) {
                                ParticlePresetKind preset = ParticlePresetKind::SPARKS;
                                if (!ParticleStringToEnum(pVal.GetString(), preset)) {
                                    done(McpToolResult::FromError(
                                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("unknown preset: ") + pVal.GetString())));
                                    return;
                                }
                                em = MakeParticleEmitterPreset(preset);
                            } else if (const auto st = ParseEmitterEntry(pVal, em); !st) {
                                done(McpToolResult::FromError(st));
                                return;
                            }
                            sys.emitters.push_back(std::move(em));
                        }
                    }
                    if (sys.emitters.empty()) {
                        ParticlePresetKind preset = ParticlePresetKind::SPARKS;
                        if (args.HasMember("preset") && args["preset"].IsString()) {
                            if (!ParticleStringToEnum(args["preset"].GetString(), preset)) {
                                done(McpToolResult::FromError(
                                    McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("unknown preset: ") + args["preset"].GetString())));
                                return;
                            }
                        }
                        sys.emitters.push_back(MakeParticleEmitterPreset(preset));
                    }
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
                    if (static_cast<bool>(attachOpts.attachToActorUuid) && world->GetActorByUuid(attachOpts.attachToActorUuid) == nullptr) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "attachToActorUuid not found")));
                        return;
                    }
                    if (static_cast<bool>(attachOpts.parentUuid) && world->GetActorByUuid(attachOpts.parentUuid) == nullptr) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "parentUuid not found")));
                        return;
                    }
                }

                Uuid expectedOwner;
                if (const auto wSt = CheckWritableDisplayPath(displayPath, overwrite, expectedOwner); !wSt) {
                    done(McpToolResult::FromError(wSt));
                    return;
                }
                ParticleCompileResult compiled;
                Uuid                  savedUuid;
                bool                  cookQueued = false;
                if (const auto sSt = SaveCompiledParticleSystem(displayPath, expectedOwner, sys, cookFlag, compiled, savedUuid, cookQueued); !sSt) {
                    done(McpToolResult::FromError(sSt));
                    return;
                }

                Uuid actorUuid;
                bool particleSubSystemEnabled = false;
                if (needsScene) {
                    if (const auto scSt = SpawnOrEditParticleActor(sceneCtx, attachOpts, savedUuid, "MCP: particle_system_create", actorUuid,
                                                                   particleSubSystemEnabled);
                        !scSt) {
                        done(McpToolResult::FromError(scSt));
                        return;
                    }
                }

                LOG_I(AUDIT_TAG, "tool=particle_system_create path=%s uuid=%s emitters=%zu", displayPath.c_str(), savedUuid.ToString().c_str(),
                      sys.emitters.size());

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", savedUuid.ToString(), alloc);
                AddStr(outDoc, "path", displayPath, alloc);
                outDoc.AddMember("emitterCount", static_cast<uint64_t>(sys.emitters.size()), alloc);
                outDoc.AddMember("cookQueued", cookQueued, alloc);
                outDoc.AddMember("compiled", BuildCompiledSummaryJson(sys, compiled, alloc), alloc);
                if (static_cast<bool>(actorUuid)) {
                    AddStr(outDoc, "actorUuid", actorUuid.ToString(), alloc);
                    outDoc.AddMember("particleSubSystemEnabled", particleSubSystemEnabled, alloc);
                }
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // ---- Tool 3: particle_system_edit (EDITOR_SAFE) ----
        {
            McpToolDesc desc;
            desc.name = "particle_system_edit";
            desc.description =
                "Edit a multi-emitter .particle system: patch settings, upsert/remove userParameters, and apply atomic emitterOps (add/duplicate/remove/rename/reorder/set_state including enabled/capacity/simTarget/simSpace/subEmitters).";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"assetUuid":{"type":"string"},"path":{"type":"string"},"settings":{"type":"object"},"userParameters":{"type":"object","properties":{"upsert":{"type":"array"},"remove":{"type":"array","items":{"type":"string"}}}},"emitterOps":{"type":"array"},"cook":{"type":"boolean","default":true}}})";
            desc.requiredTier   = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint   = false;
            desc.idempotentHint = false;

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
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::CONFLICT_STATE, "particle asset is read-only: " + item.path)));
                    return;
                }
                std::string existingText;
                if (const auto st = ReadSourceTextByUuid(item.uuid, existingText); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                ParticleSystemDesc sys;
                std::string        err;
                if (!ParseParticleSystemJson(existingText, sys, err)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, err)));
                    return;
                }

                if (args.HasMember("settings")) {
                    if (!args["settings"].IsObject() || !PatchReflectedJson(sys.settings, ToJson(args["settings"]), err)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err.empty() ? "invalid 'settings'" : err)));
                        return;
                    }
                }

                if (args.HasMember("userParameters")) {
                    if (!args["userParameters"].IsObject()) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'userParameters' must be an object")));
                        return;
                    }
                    const auto &ups = args["userParameters"];
                    if (ups.HasMember("remove")) {
                        if (!ups["remove"].IsArray()) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'userParameters.remove' must be an array")));
                            return;
                        }
                        for (const auto &n : ups["remove"].GetArray()) {
                            if (!n.IsString()) {
                                done(McpToolResult::FromError(
                                    McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'userParameters.remove' entries must be strings")));
                                return;
                            }
                            const std::string_view target(n.GetString(), n.GetStringLength());
                            std::erase_if(sys.userParameters, [&](const ParticleUserParamDesc &p) { return p.name.GetStr() == target; });
                        }
                    }
                    if (ups.HasMember("upsert")) {
                        if (!ups["upsert"].IsArray()) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'userParameters.upsert' must be an array")));
                            return;
                        }
                        for (const auto &entry : ups["upsert"].GetArray()) {
                            ParticleUserParamDesc d;
                            if (!ReadReflectedJson(ToJson(entry), d, err)) {
                                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err)));
                                return;
                            }
                            auto it = std::find_if(sys.userParameters.begin(), sys.userParameters.end(),
                                                   [&](const ParticleUserParamDesc &p) { return p.name == d.name; });
                            if (it != sys.userParameters.end())
                                *it = std::move(d);
                            else
                                sys.userParameters.push_back(std::move(d));
                        }
                    }
                }

                if (args.HasMember("emitterOps")) {
                    if (!args["emitterOps"].IsArray()) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'emitterOps' must be an array")));
                        return;
                    }
                    for (const auto &opVal : args["emitterOps"].GetArray()) {
                        if (!opVal.IsObject() || !opVal.HasMember("op") || !opVal["op"].IsString()) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "emitterOp requires string 'op'")));
                            return;
                        }
                        const std::string_view kind(opVal["op"].GetString(), opVal["op"].GetStringLength());
                        const auto             findEm = [&](std::string_view target) {
                            return std::find_if(sys.emitters.begin(), sys.emitters.end(),
                                                [&](const ParticleEmitterDesc &e) { return e.name.GetStr() == target; });
                        };

                        if (kind == "add") {
                            ParticleEmitterDesc em;
                            const JsonValue    &src = (opVal.HasMember("emitter") && opVal["emitter"].IsObject()) ? opVal["emitter"] : opVal;
                            if (const auto st = ParseEmitterEntry(src, em); !st) {
                                done(McpToolResult::FromError(st));
                                return;
                            }
                            if (opVal.HasMember("name") && opVal["name"].IsString() && opVal["name"].GetStringLength() > 0)
                                em.name = Name(opVal["name"].GetString());
                            sys.emitters.push_back(std::move(em));
                        } else if (kind == "duplicate") {
                            if (!opVal.HasMember("source") || !opVal["source"].IsString() || !opVal.HasMember("newName") ||
                                !opVal["newName"].IsString()) {
                                done(McpToolResult::FromError(
                                    McpStatus::Error(McpErrorCode::INVALID_REQUEST, "duplicate requires 'source' and 'newName'")));
                                return;
                            }
                            const auto it = findEm(opVal["source"].GetString());
                            if (it == sys.emitters.end()) {
                                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "source emitter not found")));
                                return;
                            }
                            ParticleEmitterDesc copy = *it;
                            copy.name                = Name(opVal["newName"].GetString());
                            sys.emitters.push_back(std::move(copy));
                        } else if (kind == "remove") {
                            if (!opVal.HasMember("name") || !opVal["name"].IsString()) {
                                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "remove requires 'name'")));
                                return;
                            }
                            const auto it = findEm(opVal["name"].GetString());
                            if (it == sys.emitters.end()) {
                                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "emitter not found")));
                                return;
                            }
                            sys.emitters.erase(it);
                        } else if (kind == "rename") {
                            if (!opVal.HasMember("name") || !opVal["name"].IsString() || !opVal.HasMember("newName") ||
                                !opVal["newName"].IsString()) {
                                done(McpToolResult::FromError(
                                    McpStatus::Error(McpErrorCode::INVALID_REQUEST, "rename requires 'name' and 'newName'")));
                                return;
                            }
                            const auto it = findEm(opVal["name"].GetString());
                            if (it == sys.emitters.end()) {
                                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "emitter not found")));
                                return;
                            }
                            it->name = Name(opVal["newName"].GetString());
                        } else if (kind == "reorder") {
                            if (!opVal.HasMember("order") || !opVal["order"].IsArray() || opVal["order"].Size() != sys.emitters.size()) {
                                done(McpToolResult::FromError(
                                    McpStatus::Error(McpErrorCode::INVALID_REQUEST, "reorder requires 'order' array covering all emitters")));
                                return;
                            }
                            std::vector<ParticleEmitterDesc> reordered;
                            reordered.reserve(sys.emitters.size());
                            std::unordered_set<std::string> seenOrder;
                            for (const auto &nVal : opVal["order"].GetArray()) {
                                if (!nVal.IsString()) {
                                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'order' entries must be strings")));
                                    return;
                                }
                                const std::string nameStr(nVal.GetString(), nVal.GetStringLength());
                                if (!seenOrder.emplace(nameStr).second) {
                                    done(McpToolResult::FromError(
                                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "duplicate emitter in 'order': " + nameStr)));
                                    return;
                                }
                                const auto it = findEm(nameStr);
                                if (it == sys.emitters.end()) {
                                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "emitter in 'order' not found")));
                                    return;
                                }
                                reordered.push_back(*it);
                            }
                            sys.emitters = std::move(reordered);
                        } else if (kind == "set_state") {
                            if (!opVal.HasMember("name") || !opVal["name"].IsString()) {
                                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "set_state requires 'name'")));
                                return;
                            }
                            const auto it = findEm(opVal["name"].GetString());
                            if (it == sys.emitters.end()) {
                                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "emitter not found")));
                                return;
                            }
                            if (opVal.HasMember("enabled")) {
                                if (!opVal["enabled"].IsBool()) {
                                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'enabled' must be a boolean")));
                                    return;
                                }
                                it->enabled = opVal["enabled"].GetBool();
                            }
                            if (opVal.HasMember("capacity")) {
                                if (!opVal["capacity"].IsUint()) {
                                    done(McpToolResult::FromError(
                                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'capacity' must be an unsigned integer")));
                                    return;
                                }
                                it->capacity = opVal["capacity"].GetUint();
                            }
                            if (opVal.HasMember("simTarget")) {
                                if (!opVal["simTarget"].IsString() || !ParticleStringToEnum(opVal["simTarget"].GetString(), it->simTarget)) {
                                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'simTarget'")));
                                    return;
                                }
                            }
                            if (opVal.HasMember("simSpace")) {
                                if (!opVal["simSpace"].IsString() || !ParticleStringToEnum(opVal["simSpace"].GetString(), it->simSpace)) {
                                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'simSpace'")));
                                    return;
                                }
                            }
                            if (opVal.HasMember("subEmitters")) {
                                if (!opVal["subEmitters"].IsArray()) {
                                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'subEmitters' must be an array")));
                                    return;
                                }
                                std::vector<ParticleSubEmitterRule> rules;
                                for (const auto &rVal : opVal["subEmitters"].GetArray()) {
                                    ParticleSubEmitterRule rule;
                                    if (!ReadReflectedJson(ToJson(rVal), rule, err)) {
                                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err)));
                                        return;
                                    }
                                    rules.push_back(std::move(rule));
                                }
                                it->subEmitters = std::move(rules);
                            }
                        } else {
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown emitterOp: " + std::string(kind))));
                            return;
                        }
                    }
                }

                ParticleCompileResult compiled;
                Uuid                  savedUuid;
                bool                  cookQueued = false;
                if (const auto sSt = SaveCompiledParticleSystem(item.path, item.uuid, sys, cookFlag, compiled, savedUuid, cookQueued); !sSt) {
                    done(McpToolResult::FromError(sSt));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=particle_system_edit path=%s uuid=%s emitters=%zu", item.path.c_str(), savedUuid.ToString().c_str(),
                      sys.emitters.size());

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", savedUuid.ToString(), alloc);
                AddStr(outDoc, "path", item.path, alloc);
                outDoc.AddMember("emitterCount", static_cast<uint64_t>(sys.emitters.size()), alloc);
                outDoc.AddMember("cookQueued", cookQueued, alloc);
                outDoc.AddMember("compiled", BuildCompiledSummaryJson(sys, compiled, alloc), alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // ---- Tool 4: particle_emitter_edit_stage (EDITOR_SAFE) ----
        {
            McpToolDesc desc;
            desc.name = "particle_emitter_edit_stage";
            desc.description =
                "Edit one or multiple stages (emitterInit, emitterUpdate, particleSpawn, solverUpdate, renderers) of a named emitter with add/patch/duplicate/remove/reorder/replaceStage actions.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"assetUuid":{"type":"string"},"path":{"type":"string"},"emitterName":{"type":"string"},"stage":{"type":"string","enum":["emitterInit","emitterUpdate","particleSpawn","solverUpdate","renderers"]},"ops":{"type":"array"},"stages":{"type":"object"},"cook":{"type":"boolean","default":true}},"required":["emitterName"]})";
            desc.requiredTier   = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint   = false;
            desc.idempotentHint = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("emitterName") || !args["emitterName"].IsString()) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string 'emitterName'")));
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
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::CONFLICT_STATE, "particle asset is read-only: " + item.path)));
                    return;
                }
                std::string existingText;
                if (const auto st = ReadSourceTextByUuid(item.uuid, existingText); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                ParticleSystemDesc sys;
                std::string        err;
                if (!ParseParticleSystemJson(existingText, sys, err)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, err)));
                    return;
                }
                const std::string_view targetName(args["emitterName"].GetString(), args["emitterName"].GetStringLength());
                auto                   emIt = std::find_if(sys.emitters.begin(), sys.emitters.end(),
                                                           [&](const ParticleEmitterDesc &e) { return e.name.GetStr() == targetName; });
                if (emIt == sys.emitters.end()) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "emitter not found: " + std::string(targetName))));
                    return;
                }

                if (args.HasMember("stages") && args["stages"].IsObject()) {
                    for (auto it = args["stages"].MemberBegin(); it != args["stages"].MemberEnd(); ++it) {
                        ParticleStage stage = ParticleStage::END;
                        if (!ParseStageKey(std::string_view(it->name.GetString(), it->name.GetStringLength()), stage)) {
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("unknown stage: ") + it->name.GetString())));
                            return;
                        }
                        if (const auto st = ApplyStageActions(*emIt, stage, it->value); !st) {
                            done(McpToolResult::FromError(st));
                            return;
                        }
                    }
                } else if (args.HasMember("stage") && args["stage"].IsString() && args.HasMember("ops")) {
                    ParticleStage stage = ParticleStage::END;
                    if (!ParseStageKey(args["stage"].GetString(), stage)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("unknown stage: ") + args["stage"].GetString())));
                        return;
                    }
                    if (const auto st = ApplyStageActions(*emIt, stage, args["ops"]); !st) {
                        done(McpToolResult::FromError(st));
                        return;
                    }
                } else {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected ('stage' + 'ops') or 'stages' object")));
                    return;
                }

                ParticleCompileResult compiled;
                Uuid                  savedUuid;
                bool                  cookQueued = false;
                if (const auto sSt = SaveCompiledParticleSystem(item.path, item.uuid, sys, cookFlag, compiled, savedUuid, cookQueued); !sSt) {
                    done(McpToolResult::FromError(sSt));
                    return;
                }

                const size_t emIndex = static_cast<size_t>(std::distance(sys.emitters.begin(), emIt));
                LOG_I(AUDIT_TAG, "tool=particle_emitter_edit_stage path=%s emitter=%.*s", item.path.c_str(), static_cast<int>(targetName.size()),
                      targetName.data());

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "uuid", savedUuid.ToString(), alloc);
                AddStr(outDoc, "path", item.path, alloc);
                AddStr(outDoc, "emitterName", targetName, alloc);
                outDoc.AddMember("cookQueued", cookQueued, alloc);
                const CompiledEmitterProgram *prog =
                    (compiled.succeeded && emIndex < compiled.system.emitters.size()) ? &compiled.system.emitters[emIndex] : nullptr;
                outDoc.AddMember("emitterSummary", BuildEmitterSummaryJson(*emIt, prog, alloc), alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // ---- Tool 5: particle_instance_edit (EDITOR_SAFE) ----
        {
            McpToolDesc desc;
            desc.name = "particle_instance_edit";
            desc.description =
                "Edit a scene actor's ParticleComponent (effect, rateScale, userParamOverrides, playback, cameraRelative, transform) or spawn a new particle actor with undo support.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string"},"spawnActor":{"type":"boolean","default":false},"actorName":{"type":"string"},"parentUuid":{"type":"string"},"effectUuid":{"type":"string"},"effectPath":{"type":"string"},"autoplay":{"type":"boolean"},"visible":{"type":"boolean"},"rateScale":{"type":"number","minimum":0},"budget":{"type":"integer","minimum":0},"userParamOverrides":{"type":"array"},"cameraRelative":{"type":"boolean"},"cameraOffset":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"translation":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"rotationEuler":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"scale":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3}}})";
            desc.requiredTier   = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint   = false;
            desc.idempotentHint = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                EditableSceneContext sceneCtx;
                if (const auto sSt = RequireEditableScene(sceneCtx); !sSt) {
                    done(McpToolResult::FromError(sSt));
                    return;
                }

                ParticleAttachOptions opts;
                if (const auto pSt = ParseParticleAttachOptions(args, "ParticleActor", opts); !pSt) {
                    done(McpToolResult::FromError(pSt));
                    return;
                }
                if (args.HasMember("actorUuid")) {
                    if (!args["actorUuid"].IsString() || args["actorUuid"].GetStringLength() == 0) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'actorUuid'")));
                        return;
                    }
                    opts.attachToActorUuid = Uuid::CreateFromString(args["actorUuid"].GetString());
                    if (!static_cast<bool>(opts.attachToActorUuid)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'actorUuid'")));
                        return;
                    }
                }
                if (opts.spawnActor && static_cast<bool>(opts.attachToActorUuid)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "cannot set both 'spawnActor': true and 'actorUuid'")));
                    return;
                }
                if (!opts.spawnActor && !static_cast<bool>(opts.attachToActorUuid)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected 'actorUuid' or 'spawnActor': true")));
                    return;
                }

                Uuid effectUuid;
                if (args.HasMember("effectUuid") && args["effectUuid"].IsString() && args["effectUuid"].GetStringLength() > 0) {
                    effectUuid = Uuid::CreateFromString(args["effectUuid"].GetString());
                    if (!static_cast<bool>(effectUuid)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'effectUuid'")));
                        return;
                    }
                } else if (args.HasMember("effectPath") && args["effectPath"].IsString() && args["effectPath"].GetStringLength() > 0) {
                    auto                        *catalog = sky::editor::EditorAssetCatalog::Get();
                    sky::editor::EditorAssetItem item;
                    if (!catalog || !catalog->FindByPath(args["effectPath"].GetString(), item)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "effectPath not found")));
                        return;
                    }
                    effectUuid = item.uuid;
                }

                Uuid actorUuid;
                bool subSystemEnabled = false;
                if (const auto st = SpawnOrEditParticleActor(sceneCtx, opts, effectUuid, "MCP: particle_instance_edit", actorUuid, subSystemEnabled);
                    !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "actorUuid", actorUuid.ToString(), alloc);
                if (static_cast<bool>(effectUuid))
                    AddStr(outDoc, "effectUuid", effectUuid.ToString(), alloc);
                outDoc.AddMember("particleSubSystemEnabled", subSystemEnabled, alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // ---- Tool 6: particle_create_texture (EDITOR_SAFE) ----
        {
            McpToolDesc desc;
            desc.name = "particle_create_texture";
            desc.description =
                "Procedurally generate a deterministic RGBA8 particle sprite PNG texture (soft_circle, glow, spark, smoke_puff, ring, streak; optional SubUV atlas), save it to a writable mount, and optionally cook it.";
            desc.inputSchemaJson =
                R"json({"type":"object","properties":{"path":{"type":"string","description":"Writable mount path, e.g. Project/Textures/fire_glow.png"},"preset":{"type":"string","enum":["soft_circle","glow","spark","smoke_puff","ring","streak"],"default":"soft_circle"},"size":{"type":"integer","minimum":32,"maximum":512,"default":128},"softness":{"type":"number","minimum":0.05,"maximum":1.0,"default":0.5},"exponent":{"type":"number","minimum":0.25,"maximum":8.0,"default":2.0},"seed":{"type":"integer","minimum":0,"default":1337},"subUvCols":{"type":"integer","minimum":1,"maximum":4,"default":1},"subUvRows":{"type":"integer","minimum":1,"maximum":4,"default":1},"premultiplyAlpha":{"type":"boolean","default":false},"overwrite":{"type":"boolean","default":true},"cook":{"type":"boolean","default":true}},"required":["path"]})json";
            desc.requiredTier   = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint   = false;
            desc.idempotentHint = false;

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
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("unsupported texture preset: ") + args["preset"].GetString())));
                        return;
                    }
                }
                if (args.HasMember("size") && args["size"].IsUint())
                    texDesc.size = args["size"].GetUint();
                if (args.HasMember("softness") && args["softness"].IsNumber())
                    texDesc.softness = static_cast<float>(args["softness"].GetDouble());
                if (args.HasMember("exponent") && args["exponent"].IsNumber())
                    texDesc.exponent = static_cast<float>(args["exponent"].GetDouble());
                if (args.HasMember("seed") && args["seed"].IsUint())
                    texDesc.seed = args["seed"].GetUint();
                if (args.HasMember("subUvCols") && args["subUvCols"].IsUint())
                    texDesc.subUvCols = args["subUvCols"].GetUint();
                if (args.HasMember("subUvRows") && args["subUvRows"].IsUint())
                    texDesc.subUvRows = args["subUvRows"].GetUint();
                if (!ParseOptionalBool(args, "premultiplyAlpha", false, texDesc.premultiplyAlpha)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'premultiplyAlpha' must be a boolean")));
                    return;
                }

                std::vector<uint8_t> pngBytes;
                uint32_t             width = 0u, height = 0u;
                std::string          genErr;
                if (!GenerateParticleTexturePng(texDesc, pngBytes, width, height, genErr)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, genErr)));
                    return;
                }

                std::string displayPath = args["path"].GetString();
                if (!EndsWithCaseInsensitive(displayPath, ".png"))
                    displayPath += ".png";
                bool overwrite = true, cookFlag = true;
                if (!ParseOptionalBool(args, "overwrite", true, overwrite) || !ParseOptionalBool(args, "cook", true, cookFlag)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'overwrite' and 'cook' must be booleans")));
                    return;
                }
                auto *mutSvc = sky::editor::AssetMutationService::Get();
                if (mutSvc == nullptr) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable")));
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
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::CONFLICT_STATE, saveSt.message.empty() ? "failed to save PNG" : saveSt.message)));
                    return;
                }
                bool cookQueued = false;
                if (cookFlag) {
                    if (auto *cookSvc = sky::editor::AssetCookService::Get(); cookSvc != nullptr) {
                        cookSvc->RequestCook(savedUuid);
                        cookQueued = true;
                    }
                }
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
