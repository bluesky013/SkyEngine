//
// Created on 2026/12/15.
//

#include <mcp_editor/McpEditorProvider.h>

#include "McpJsonReflection.h"

#include <core/logger/Logger.h>
#include <core/util/Uuid.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/AssetCookService.h>
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/log/LogService.h>
#include <editor/core/play/PlaySession.h>
#include <editor/core/profiler/FrameProfilerModel.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/PropertyChangeNotifier.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <editor/core/property/PropertyModel.h>
#include <editor/core/viewport/EditorCamera.h>
#include <editor/core/viewport/ViewportManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <mcp/McpRegistry.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <script/ScriptReflectionBridge.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

static const char *AUDIT_TAG = "McpAudit";

namespace sky::mcp {
namespace {

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

    void AddStr(JsonValue &obj, const char *key, std::string_view val, JsonAlloc &alloc)
    {
        JsonValue v;
        v.SetString(val.data(), static_cast<rapidjson::SizeType>(val.size()), alloc);
        obj.AddMember(rapidjson::StringRef(key), v, alloc);
    }

    std::string ToJson(const rapidjson::Document &doc)
    {
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        doc.Accept(writer);
        return std::string(buf.GetString(), buf.GetSize());
    }

    bool ParseObjectArgs(std::string_view jsonText, rapidjson::Document &doc)
    {
        if (jsonText.empty()) {
            doc.SetObject();
            return true;
        }
        doc.Parse(jsonText.data(), jsonText.size());
        return !doc.HasParseError() && doc.IsObject();
    }

    std::string ToLowerCopy(std::string_view text)
    {
        std::string out(text);
        std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return out;
    }

    bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle)
    {
        if (needle.empty()) {
            return true;
        }
        return ToLowerCopy(haystack).find(ToLowerCopy(needle)) != std::string::npos;
    }

    std::string_view PlayStateToString(editor::PlayState state)
    {
        switch (state) {
        case editor::PlayState::Editing:
            return "Editing";
        case editor::PlayState::Playing:
            return "Playing";
        case editor::PlayState::Paused:
            return "Paused";
        default:
            return "Unknown";
        }
    }

    std::string_view CookStateToString(editor::AssetCookState state)
    {
        switch (state) {
        case editor::AssetCookState::NotCooked:
            return "NotCooked";
        case editor::AssetCookState::Cooking:
            return "Cooking";
        case editor::AssetCookState::Ready:
            return "Ready";
        case editor::AssetCookState::Failed:
            return "Failed";
        default:
            return "Unknown";
        }
    }

    bool IsPieActive(const editor::EditorHostServices &services)
    {
        return services.playSession != nullptr && services.playSession->GetState() != editor::PlayState::Editing;
    }

    McpStatus RequireWorld(World *&outWorld)
    {
        outWorld      = nullptr;
        auto *ctx     = editor::EditorWorldContext::Get();
        auto *world   = ctx != nullptr ? ctx->GetWorld() : nullptr;
        if (world == nullptr) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "no active editor world");
        }
        outWorld = world;
        return McpStatus::Success();
    }

    editor::SceneDocument *ResolveEditableSceneDocument(const editor::EditorHostServices &services)
    {
        if (!services.activeSceneDocument) {
            return nullptr;
        }
        auto *doc = services.activeSceneDocument();
        return (doc != nullptr && !doc->IsReadOnly() && doc->SupportsStructureCommands()) ? doc : nullptr;
    }

    McpStatus RequireEditableWorld(const editor::EditorHostServices &services, World *&outWorld)
    {
        outWorld = nullptr;
        if (IsPieActive(services)) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "cannot mutate edit world while Play-In-Editor is active");
        }
        if (auto *doc = ResolveEditableSceneDocument(services); doc != nullptr && doc->GetWorld() != nullptr) {
            outWorld = doc->GetWorld();
            return McpStatus::Success();
        }
        auto *ctx = editor::EditorWorldContext::Get();
        if (ctx == nullptr || ctx->GetWorld() == nullptr) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "no active editor world");
        }
        if (!ctx->IsEditable()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "editor world is currently read-only");
        }
        outWorld = ctx->GetWorld();
        return McpStatus::Success();
    }

    std::string ResolveComponentTypeName(const ComponentBase &comp)
    {
        if (const auto *node = GetTypeNode(comp.GetTypeId()); node != nullptr && node->info != nullptr) {
            return std::string(node->info->name);
        }
        return comp.GetTypeId().ToString();
    }

    ComponentBase *FindComponentByTypeName(Actor &actor, std::string_view typeName)
    {
        auto *ctx = SerializationContext::Get();
        if (ctx != nullptr) {
            if (const auto *node = ctx->FindType(typeName); node != nullptr && node->info != nullptr) {
                if (auto *comp = actor.GetComponent(node->info->registeredId); comp != nullptr) {
                    return comp;
                }
            }
        }
        for (const auto &entry : actor.GetComponents()) {
            if (entry.second != nullptr && ResolveComponentTypeName(*entry.second) == typeName) {
                return entry.second.get();
            }
        }
        return nullptr;
    }

    struct ResolvedComponentTarget {
        bool                 isPersistentData = false;
        const TypeInfoRT    *ownerType        = nullptr;
        void                *ownerPtr         = nullptr;
        std::string          topField;
        std::string          subField;
    };

    McpStatus ResolveComponentMemberTarget(ComponentBase           &comp,
                                           std::string_view         propertyPath,
                                           ResolvedComponentTarget &outTarget)
    {
        if (propertyPath.empty()) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "property path is empty");
        }
        const size_t dot = propertyPath.find('.');
        outTarget.topField = dot == std::string_view::npos ? std::string(propertyPath)
                                                           : std::string(propertyPath.substr(0, dot));
        outTarget.subField = dot == std::string_view::npos ? std::string() : std::string(propertyPath.substr(dot + 1));

        // Prefer ComponentAdaptor persistent data when the field is declared there.
        if (const auto *pType = comp.GetPersistentDataType(); pType != nullptr && comp.GetPersistentData() != nullptr) {
            if (const auto *pNode = GetTypeNode(pType);
                pNode != nullptr && pNode->members.find(outTarget.topField) != pNode->members.end()) {
                outTarget.isPersistentData = true;
                outTarget.ownerType        = pType;
                outTarget.ownerPtr         = comp.GetPersistentData();
                return McpStatus::Success();
            }
        }

        // Fall back to the reflected component object itself (e.g. TransformComponent::translation).
        const auto *compNode = GetTypeNode(comp.GetTypeId());
        void       *compPtr  = comp.GetReflectedObject();
        if (compNode != nullptr && compNode->info != nullptr && compPtr != nullptr &&
            compNode->members.find(outTarget.topField) != compNode->members.end()) {
            outTarget.isPersistentData = false;
            outTarget.ownerType        = compNode->info;
            outTarget.ownerPtr         = compPtr;
            return McpStatus::Success();
        }

        return McpStatus::Error(McpErrorCode::NOT_FOUND,
                                "property '" + outTarget.topField + "' not found on component '" +
                                    ResolveComponentTypeName(comp) + "'");
    }

    McpStatus ReadComponentPropertyJson(ComponentBase   &comp,
                                        std::string_view propertyPath,
                                        JsonValue       &outVal,
                                        JsonAlloc       &alloc)
    {
        ResolvedComponentTarget target;
        const auto              rStatus = ResolveComponentMemberTarget(comp, propertyPath, target);
        if (!rStatus) {
            return rStatus;
        }
        auto                 ownerObj = script::ScriptObject::BorrowMutable(target.ownerPtr, target.ownerType);
        script::ScriptObject memberObj;
        const auto           gDiag = script::ScriptReflectionBridge::GetMember(ownerObj, target.topField, memberObj);
        if (!gDiag) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, gDiag.message);
        }
        if (!target.subField.empty()) {
            script::ScriptObject subObj;
            const auto           sDiag = script::ScriptReflectionBridge::GetMember(memberObj, target.subField, subObj);
            if (!sDiag) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND, sDiag.message);
            }
            return ScriptObjectToJsonValue(subObj, outVal, alloc);
        }
        return ScriptObjectToJsonValue(memberObj, outVal, alloc);
    }

    void SerializeActorSummary(const Actor &actor, JsonValue &outObj, JsonAlloc &alloc)
    {
        outObj.SetObject();
        AddStr(outObj, "uuid", actor.GetUuid().ToString(), alloc);
        AddStr(outObj, "name", actor.GetName(), alloc);

        if (const auto *trans = actor.GetComponent<TransformComponent>(); trans != nullptr) {
            if (const auto *parentTrans = trans->GetParent(); parentTrans != nullptr && parentTrans->GetActor() != nullptr) {
                AddStr(outObj, "parentUuid", parentTrans->GetActor()->GetUuid().ToString(), alloc);
            }
            const auto &pos = trans->GetLocalTranslation();
            JsonValue   tArr(rapidjson::kArrayType);
            tArr.PushBack(pos.x, alloc);
            tArr.PushBack(pos.y, alloc);
            tArr.PushBack(pos.z, alloc);
            outObj.AddMember("translation", tArr, alloc);
        }

        JsonValue comps(rapidjson::kArrayType);
        for (const auto &entry : actor.GetComponents()) {
            if (entry.second == nullptr) {
                continue;
            }
            const std::string cName = ResolveComponentTypeName(*entry.second);
            JsonValue         cv;
            cv.SetString(cName.data(), static_cast<rapidjson::SizeType>(cName.size()), alloc);
            comps.PushBack(cv, alloc);
        }
        outObj.AddMember("components", comps, alloc);
    }

    void SerializeActorDetail(Actor &actor, JsonValue &outObj, JsonAlloc &alloc)
    {
        SerializeActorSummary(actor, outObj, alloc);

        JsonValue compDetails(rapidjson::kObjectType);
        for (const auto &entry : actor.GetComponents()) {
            if (entry.second == nullptr) {
                continue;
            }
            auto             *comp  = entry.second.get();
            const std::string cName = ResolveComponentTypeName(*comp);
            JsonValue         cObj(rapidjson::kObjectType);

            if (const auto *pType = comp->GetPersistentDataType();
                pType != nullptr && comp->GetPersistentData() != nullptr) {
                auto obj = script::ScriptObject::BorrowConst(comp->GetPersistentData(), pType);
                JsonValue props;
                if (ScriptObjectToJsonValue(obj, props, alloc) && props.IsObject()) {
                    cObj.AddMember("properties", props, alloc);
                }
            } else if (const auto *cNode = GetTypeNode(comp->GetTypeId());
                       cNode != nullptr && cNode->info != nullptr && comp->GetReflectedObject() != nullptr) {
                auto obj = script::ScriptObject::BorrowConst(comp->GetReflectedObject(), cNode->info);
                JsonValue props;
                if (ScriptObjectToJsonValue(obj, props, alloc) && props.IsObject()) {
                    cObj.AddMember("properties", props, alloc);
                }
            }

            JsonValue cKey;
            cKey.SetString(cName.data(), static_cast<rapidjson::SizeType>(cName.size()), alloc);
            compDetails.AddMember(cKey, cObj, alloc);
        }
        outObj.AddMember("componentData", compDetails, alloc);
    }

    void NotifyAfterEdit(const editor::EditorHostServices &, std::string_view resourceUri)
    {
        editor::EditorCore::GetPropertyChanges().Notify();
        if (!resourceUri.empty()) {
            if (auto *reg = McpRegistry::Get(); reg != nullptr) {
                reg->NotifyResourceUpdated(resourceUri);
            }
        }
    }

    World *ResolveBoundEditableWorld(const Uuid &expectedRuntimeId)
    {
        auto *ctx   = editor::EditorWorldContext::Get();
        auto *world = (ctx != nullptr && ctx->IsEditable()) ? ctx->GetWorld() : nullptr;
        if (world == nullptr || world->GetRuntimeId() != expectedRuntimeId) {
            return nullptr;
        }
        return world;
    }

    class McpActorCreateCommand final : public editor::UndoCommand {
    public:
        McpActorCreateCommand(Uuid                   inWorldRuntimeId,
                              std::unique_ptr<Actor> inActor,
                              Uuid                   inParentUuid)
            : UndoCommand("MCP: actor_create")
            , worldRuntimeId(inWorldRuntimeId)
            , actorUuid(inActor != nullptr ? inActor->GetUuid() : Uuid{})
            , parentUuid(inParentUuid)
            , detachedActor(std::move(inActor))
        {
        }

        void Do() override
        {
            (void)TryDo();
        }

        void Undo() override
        {
            (void)TryUndo();
        }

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
                    attached->SetParent(parent);
                }
            }
            return true;
        }

        bool TryUndo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            if (world == nullptr || !static_cast<bool>(actorUuid)) {
                return false;
            }
            auto *actor = world->GetActorByUuid(actorUuid);
            if (actor == nullptr) {
                return false;
            }
            detachedActor = world->DetachFromWorld(actor);
            return detachedActor != nullptr;
        }

        const Uuid &GetActorUuid() const
        {
            return actorUuid;
        }

    private:
        Uuid                   worldRuntimeId;
        Uuid                   actorUuid;
        Uuid                   parentUuid;
        std::unique_ptr<Actor> detachedActor;
    };

    class McpActorDeleteCommand final : public editor::UndoCommand {
    public:
        McpActorDeleteCommand(Uuid inWorldRuntimeId, Uuid inActorUuid)
            : UndoCommand("MCP: actor_delete"), worldRuntimeId(inWorldRuntimeId), actorUuid(inActorUuid)
        {
        }

        void Do() override
        {
            (void)TryDo();
        }

        void Undo() override
        {
            (void)TryUndo();
        }

        bool TryDo() override
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            if (world == nullptr || !static_cast<bool>(actorUuid)) {
                return false;
            }
            auto *actor = world->GetActorByUuid(actorUuid);
            if (actor == nullptr) {
                return false;
            }
            if (const auto *trans = actor->GetComponent<TransformComponent>();
                trans != nullptr && trans->GetParent() != nullptr && trans->GetParent()->GetActor() != nullptr) {
                parentUuid = trans->GetParent()->GetActor()->GetUuid();
            }
            detachedActor = world->DetachFromWorld(actor);
            return detachedActor != nullptr;
        }

        bool TryUndo() override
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
                    attached->SetParent(parent);
                }
            }
            return true;
        }

    private:
        Uuid                   worldRuntimeId;
        Uuid                   actorUuid;
        Uuid                   parentUuid;
        std::unique_ptr<Actor> detachedActor;
    };

    class McpComponentPropertyCommand final : public editor::UndoCommand {
    public:
        McpComponentPropertyCommand(Uuid        inWorldRuntimeId,
                                    Uuid        inActorUuid,
                                    std::string inCompTypeName,
                                    std::string inTopField,
                                    bool        inIsPersistent,
                                    Any         inOldValue,
                                    Any         inNewValue)
            : UndoCommand("MCP: component_set_property")
            , worldRuntimeId(inWorldRuntimeId)
            , actorUuid(inActorUuid)
            , compTypeName(std::move(inCompTypeName))
            , topField(std::move(inTopField))
            , isPersistent(inIsPersistent)
            , oldValue(std::move(inOldValue))
            , newValue(std::move(inNewValue))
        {
        }

        void Do() override
        {
            (void)TryDo();
        }

        void Undo() override
        {
            (void)TryUndo();
        }

        bool TryDo() override
        {
            return ApplyValue(newValue);
        }

        bool TryUndo() override
        {
            return ApplyValue(oldValue);
        }

        const std::string &GetLastError() const
        {
            return lastError;
        }

    private:
        bool ApplyValue(const Any &val)
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            if (world == nullptr) {
                lastError = "bound edit world is no longer active or editable";
                return false;
            }
            auto *actor = world->GetActorByUuid(actorUuid);
            if (actor == nullptr) {
                lastError = "actor no longer exists";
                return false;
            }
            auto *comp = FindComponentByTypeName(*actor, compTypeName);
            if (comp == nullptr) {
                lastError = "component no longer exists";
                return false;
            }
            if (isPersistent) {
                if (!comp->SetPersistentField(topField, val, &lastError)) {
                    return false;
                }
                return true;
            }
            const auto *compNode = GetTypeNode(comp->GetTypeId());
            void       *compPtr  = comp->GetReflectedObject();
            if (compNode == nullptr || compNode->info == nullptr || compPtr == nullptr) {
                lastError = "component reflection object unavailable";
                return false;
            }
            auto       ownerObj = script::ScriptObject::BorrowMutable(compPtr, compNode->info);
            const auto diag     = script::ScriptReflectionBridge::SetMember(ownerObj, topField, val);
            if (!diag) {
                lastError = diag.message;
                return false;
            }
            comp->NotifyDataChanged(topField);
            return true;
        }

        Uuid        worldRuntimeId;
        Uuid        actorUuid;
        std::string compTypeName;
        std::string topField;
        bool        isPersistent = false;
        Any         oldValue;
        Any         newValue;
        std::string lastError;
    };

} // namespace

    McpEditorProvider::McpEditorProvider() : captureState(std::make_shared<CaptureRegistry>())
    {
    }

    McpEditorProvider::~McpEditorProvider()
    {
        CancelPendingCaptures();
    }

    std::string_view McpEditorProvider::GetProviderId() const
    {
        return "sky.mcp.editor";
    }

    void McpEditorProvider::CancelPendingCaptures()
    {
        if (captureState == nullptr) {
            return;
        }
        std::vector<std::shared_ptr<PendingCapture>> snapshot;
        {
            std::lock_guard<std::mutex> lock(captureState->mutex);
            snapshot.reserve(captureState->pending.size());
            for (const auto &kv : captureState->pending) {
                snapshot.push_back(kv.second);
            }
            captureState->pending.clear();
        }
        const auto cancelled = McpStatus::Error(McpErrorCode::CANCELLED, "viewport capture cancelled on teardown");
        for (const auto &entry : snapshot) {
            if (!entry->completed.exchange(true, std::memory_order_acq_rel) && entry->done) {
                entry->done(McpToolResult::FromError(cancelled));
            }
        }
    }

    bool McpEditorProvider::Register(McpRegistry &reg)
    {
        const auto owner = GetProviderId();
        bool       ok    = true;

        // Resource: sky://world/hierarchy
        {
            McpResourceDesc desc;
            desc.uri          = "sky://world/hierarchy";
            desc.name         = "World Hierarchy";
            desc.description  = "All actors in the active editor world with parent links, components, and transforms.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                World     *world  = nullptr;
                const auto status = RequireWorld(world);
                if (!status) {
                    return McpResourceResult::FromError(req.uri, status);
                }
                const auto         *worldCtx = editor::EditorWorldContext::Get();
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("editable", worldCtx != nullptr && worldCtx->IsEditable(), alloc);
                JsonValue actorsArr(rapidjson::kArrayType);
                for (const auto &actorPtr : world->GetActors()) {
                    if (actorPtr == nullptr) {
                        continue;
                    }
                    JsonValue item;
                    SerializeActorSummary(*actorPtr, item, alloc);
                    actorsArr.PushBack(item, alloc);
                }
                doc.AddMember("count", static_cast<uint64_t>(actorsArr.Size()), alloc);
                doc.AddMember("actors", actorsArr, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // Resource template: sky://world/actor/{uuid}
        {
            McpResourceDesc desc;
            desc.uri          = "sky://world/actor/{uuid}";
            desc.isTemplate   = true;
            desc.name         = "Actor Detail";
            desc.description  = "Full actor components and reflected properties for a specific actor UUID.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                World     *world  = nullptr;
                const auto status = RequireWorld(world);
                if (!status) {
                    return McpResourceResult::FromError(req.uri, status);
                }
                const auto it = req.pathParams.find("uuid");
                if (it == req.pathParams.end() || it->second.empty()) {
                    return McpResourceResult::FromError(
                        req.uri, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing actor uuid"));
                }
                const Uuid id = Uuid::CreateFromString(it->second);
                if (!static_cast<bool>(id)) {
                    return McpResourceResult::FromError(
                        req.uri, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actor uuid format"));
                }
                auto *actor = world->GetActorByUuid(id);
                if (actor == nullptr) {
                    return McpResourceResult::FromError(
                        req.uri, McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found: " + it->second));
                }
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                JsonValue           detail;
                SerializeActorDetail(*actor, detail, alloc);
                static_cast<JsonValue &>(doc) = std::move(detail);
                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // Resource: sky://editor/state
        {
            McpResourceDesc desc;
            desc.uri          = "sky://editor/state";
            desc.name         = "Editor State";
            desc.description  = "Active editor world editability, Play-In-Editor state, undo/redo counts, and viewports.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                const auto          services = editor::EditorHostServiceRegistry::Get()->GetServices();
                const auto         *worldCtx = editor::EditorWorldContext::Get();
                const auto         &cmdSvc   = editor::EditorCore::GetCommandService();
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();

                const bool hasEditableDoc = ResolveEditableSceneDocument(services) != nullptr;
                doc.AddMember("hasWorld", worldCtx != nullptr && worldCtx->GetWorld() != nullptr, alloc);
                doc.AddMember("editable", ((worldCtx != nullptr && worldCtx->IsEditable()) || hasEditableDoc) && !IsPieActive(services), alloc);
                doc.AddMember("canUndo", cmdSvc.CanUndo(), alloc);
                doc.AddMember("canRedo", cmdSvc.CanRedo(), alloc);
                doc.AddMember("undoCount", cmdSvc.GetUndoCount(), alloc);
                doc.AddMember("redoCount", cmdSvc.GetRedoCount(), alloc);
                doc.AddMember("propertyRevision", editor::EditorCore::GetPropertyChanges().GetRevision(), alloc);

                if (services.playSession != nullptr) {
                    AddStr(doc, "pieState", PlayStateToString(services.playSession->GetState()), alloc);
                    doc.AddMember("pieTime", static_cast<double>(services.playSession->GetTime()), alloc);
                } else {
                    AddStr(doc, "pieState", "Editing", alloc);
                    doc.AddMember("pieTime", 0.0, alloc);
                }

                JsonValue viewports(rapidjson::kArrayType);
                if (services.viewportManager != nullptr) {
                    for (const auto &vp : services.viewportManager->GetAll()) {
                        JsonValue item(rapidjson::kObjectType);
                        AddStr(item, "id", vp.id, alloc);
                        AddStr(item, "title", vp.title, alloc);
                        item.AddMember("width", vp.width, alloc);
                        item.AddMember("height", vp.height, alloc);
                        viewports.PushBack(item, alloc);
                    }
                }
                doc.AddMember("viewports", viewports, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(doc));
            }) && ok;
        }

        // Tool: world_query_actors (Tier 0)
        {
            McpToolDesc desc;
            desc.name        = "world_query_actors";
            desc.description = "Query actors in the active editor world by optional name substring and component type.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"nameContains":{"type":"string","default":""},"componentType":{"type":"string","default":""},"limit":{"type":"integer","minimum":1,"maximum":1000,"default":200}}})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                World     *world  = nullptr;
                const auto status = RequireWorld(world);
                if (!status) {
                    done(McpToolResult::FromError(status));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                std::string nameFilter;
                std::string compFilter;
                uint64_t    limit = 200;
                if (args.HasMember("nameContains") && args["nameContains"].IsString()) {
                    nameFilter = args["nameContains"].GetString();
                }
                if (args.HasMember("componentType") && args["componentType"].IsString()) {
                    compFilter = args["componentType"].GetString();
                }
                if (args.HasMember("limit") && args["limit"].IsUint64()) {
                    limit = std::clamp<uint64_t>(args["limit"].GetUint64(), 1u, 1000u);
                }

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                JsonValue           arr(rapidjson::kArrayType);
                for (const auto &actorPtr : world->GetActors()) {
                    if (actorPtr == nullptr || arr.Size() >= limit) {
                        continue;
                    }
                    if (!ContainsCaseInsensitive(actorPtr->GetName(), nameFilter)) {
                        continue;
                    }
                    if (!compFilter.empty() && FindComponentByTypeName(*actorPtr, compFilter) == nullptr) {
                        continue;
                    }
                    JsonValue item;
                    SerializeActorSummary(*actorPtr, item, alloc);
                    arr.PushBack(item, alloc);
                }
                doc.AddMember("count", static_cast<uint64_t>(arr.Size()), alloc);
                doc.AddMember("actors", arr, alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: actor_create (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "actor_create";
            desc.description = "Create an actor in the edit world inside an undoable CommandService transaction.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"name":{"type":"string","default":"Actor"},"parentUuid":{"type":"string","default":""},"translation":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"components":{"type":"array","items":{"type":"string"}}}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                World     *world    = nullptr;
                const auto wStatus  = RequireEditableWorld(services, world);
                if (!wStatus) {
                    done(McpToolResult::FromError(wStatus));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }

                std::string actorName = "Actor";
                if (args.HasMember("name") && args["name"].IsString()) {
                    actorName = args["name"].GetString();
                }

                Uuid parentUuid;
                if (args.HasMember("parentUuid") && args["parentUuid"].IsString() &&
                    args["parentUuid"].GetStringLength() > 0) {
                    parentUuid = Uuid::CreateFromString(args["parentUuid"].GetString());
                    if (!static_cast<bool>(parentUuid) || world->GetActorByUuid(parentUuid) == nullptr) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::NOT_FOUND, "parent actor not found")));
                        return;
                    }
                }

                if (auto *sceneDoc = ResolveEditableSceneDocument(services); sceneDoc != nullptr) {
                    const Uuid                   createdId = Uuid::Create();
                    editor::SceneStructureRequest req;
                    req.operation     = editor::SceneStructureOperation::CREATE;
                    req.parent        = parentUuid;
                    req.createdEntity = createdId;
                    req.name          = actorName;
                    req.creatorId     = "Actor";

                    auto &cmdSvc = editor::EditorCore::GetCommandService();
                    cmdSvc.BeginTransaction("MCP: actor_create");
                    bool okExec = cmdSvc.Execute(sceneDoc->MakeStructureCommand(req));

                    if (okExec && args.HasMember("translation")) {
                        if (!args["translation"].IsArray() || args["translation"].Size() != 3 || !args["translation"][0].IsNumber() ||
                            !args["translation"][1].IsNumber() || !args["translation"][2].IsNumber()) {
                            cmdSvc.EndTransaction();
                            cmdSvc.Undo();
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'translation' must be a 3-number array")));
                            return;
                        }
                        editor::SceneTransformState trState;
                        if (sceneDoc->ReadTransform(createdId, trState)) {
                            Transform after   = trState.local;
                            const auto &t     = args["translation"];
                            after.translation = Vector3(static_cast<float>(t[0].GetDouble()), static_cast<float>(t[1].GetDouble()),
                                                        static_cast<float>(t[2].GetDouble()));
                            okExec            = cmdSvc.Execute(sceneDoc->MakeTransformCommand(trState, after));
                        }
                    }

                    if (okExec && args.HasMember("components")) {
                        if (!args["components"].IsArray()) {
                            cmdSvc.EndTransaction();
                            cmdSvc.Undo();
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'components' must be an array of component type names")));
                            return;
                        }
                        auto *ctx = SerializationContext::Get();
                        for (rapidjson::SizeType i = 0; i < args["components"].Size() && okExec; ++i) {
                            if (!args["components"][i].IsString()) {
                                okExec = false;
                                break;
                            }
                            const std::string compName = args["components"][i].GetString();
                            if (compName == "TransformComponent") {
                                continue;
                            }
                            const auto *node = ctx != nullptr ? ctx->FindType(compName) : nullptr;
                            if (node == nullptr || node->info == nullptr) {
                                cmdSvc.EndTransaction();
                                cmdSvc.Undo();
                                done(McpToolResult::FromError(
                                    McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown component type: " + compName)));
                                return;
                            }
                            editor::SceneComponentRequest cReq;
                            cReq.operation     = editor::SceneComponentOperation::ADD;
                            cReq.entity        = createdId;
                            cReq.componentType = node->info->registeredId;
                            cReq.revision      = sceneDoc->GetEditRevision();
                            okExec             = cmdSvc.Execute(sceneDoc->MakeComponentCommand(cReq));
                        }
                    }
                    cmdSvc.EndTransaction();
                    if (!okExec) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INTERNAL_ERROR,
                                             sceneDoc->GetLastError().empty() ? "failed to create actor in scene layer" : sceneDoc->GetLastError())));
                        return;
                    }
                    LOG_I(AUDIT_TAG, "tool=actor_create uuid=%s name=%s", createdId.ToString().c_str(), actorName.c_str());
                    NotifyAfterEdit(services, "sky://world/hierarchy");
                    rapidjson::Document doc(rapidjson::kObjectType);
                    auto               &alloc = doc.GetAllocator();
                    if (const auto *created = sceneDoc->GetWorld() ? sceneDoc->GetWorld()->GetActorByUuid(createdId) : nullptr; created != nullptr) {
                        JsonValue summary;
                        SerializeActorSummary(*created, summary, alloc);
                        static_cast<JsonValue &>(doc) = std::move(summary);
                    } else {
                        AddStr(doc, "uuid", createdId.ToString(), alloc);
                    }
                    done(McpToolResult::OkJson(ToJson(doc)));
                    return;
                }

                auto newActor = std::make_unique<Actor>(Uuid::Create());
                newActor->SetName(actorName);
                auto *trans = newActor->AddComponent<TransformComponent>();
                if (args.HasMember("translation")) {
                    if (!args["translation"].IsArray() || args["translation"].Size() != 3 ||
                        !args["translation"][0].IsNumber() || !args["translation"][1].IsNumber() ||
                        !args["translation"][2].IsNumber()) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INVALID_REQUEST, "'translation' must be a 3-number array")));
                        return;
                    }
                    if (trans != nullptr) {
                        const auto &t = args["translation"];
                        trans->SetLocalTranslation(
                            Vector3(static_cast<float>(t[0].GetDouble()),
                                    static_cast<float>(t[1].GetDouble()),
                                    static_cast<float>(t[2].GetDouble())));
                    }
                }

                if (args.HasMember("components")) {
                    if (!args["components"].IsArray()) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INVALID_REQUEST, "'components' must be an array of component type names")));
                        return;
                    }
                    auto *ctx = SerializationContext::Get();
                    for (rapidjson::SizeType i = 0; i < args["components"].Size(); ++i) {
                        if (!args["components"][i].IsString()) {
                            done(McpToolResult::FromError(McpStatus::Error(
                                McpErrorCode::INVALID_REQUEST, "'components' entries must be strings")));
                            return;
                        }
                        const std::string compName = args["components"][i].GetString();
                        if (compName == "TransformComponent") {
                            continue;
                        }
                        const auto *node = ctx != nullptr ? ctx->FindType(compName) : nullptr;
                        if (node == nullptr || node->info == nullptr) {
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown component type: " + compName)));
                            return;
                        }
                        if (newActor->AddComponent(node->info->registeredId) == nullptr) {
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to add component: " + compName)));
                            return;
                        }
                    }
                }

                const Uuid createdId = newActor->GetUuid();
                auto      &cmdSvc    = editor::EditorCore::GetCommandService();
                cmdSvc.BeginTransaction("MCP: actor_create");
                const bool executed = cmdSvc.Execute(
                    std::make_unique<McpActorCreateCommand>(world->GetRuntimeId(), std::move(newActor), parentUuid));
                cmdSvc.EndTransaction();
                if (!executed) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to attach actor to world")));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=actor_create uuid=%s name=%s", createdId.ToString().c_str(), actorName.c_str());
                NotifyAfterEdit(services, "sky://world/hierarchy");

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                if (const auto *created = world->GetActorByUuid(createdId); created != nullptr) {
                    JsonValue summary;
                    SerializeActorSummary(*created, summary, alloc);
                    static_cast<JsonValue &>(doc) = std::move(summary);
                } else {
                    AddStr(doc, "uuid", createdId.ToString(), alloc);
                }
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: actor_delete (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "actor_delete";
            desc.description = "Delete an actor from the edit world inside an undoable CommandService transaction.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"uuid":{"type":"string"}},"required":["uuid"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = true;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                World     *world    = nullptr;
                const auto wStatus  = RequireEditableWorld(services, world);
                if (!wStatus) {
                    done(McpToolResult::FromError(wStatus));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("uuid") || !args["uuid"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'uuid'")));
                    return;
                }
                const Uuid id = Uuid::CreateFromString(args["uuid"].GetString());
                if (!static_cast<bool>(id) || world->GetActorByUuid(id) == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found")));
                    return;
                }

                auto &cmdSvc = editor::EditorCore::GetCommandService();
                bool  executed = false;
                if (auto *sceneDoc = ResolveEditableSceneDocument(services); sceneDoc != nullptr) {
                    editor::SceneStructureRequest req;
                    req.operation = editor::SceneStructureOperation::DELETE_SUBTREE;
                    if (!sceneDoc->ReadTransform(id, req.expected)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found in scene document")));
                        return;
                    }
                    cmdSvc.BeginTransaction("MCP: actor_delete");
                    executed = cmdSvc.Execute(sceneDoc->MakeStructureCommand(req));
                    cmdSvc.EndTransaction();
                } else {
                    cmdSvc.BeginTransaction("MCP: actor_delete");
                    executed = cmdSvc.Execute(std::make_unique<McpActorDeleteCommand>(world->GetRuntimeId(), id));
                    cmdSvc.EndTransaction();
                }
                if (!executed) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to delete actor")));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=actor_delete uuid=%s", id.ToString().c_str());
                NotifyAfterEdit(services, "sky://world/hierarchy");

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("deleted", true, alloc);
                AddStr(doc, "uuid", id.ToString(), alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: component_get_property (Tier 0)
        {
            McpToolDesc desc;
            desc.name        = "component_get_property";
            desc.description = "Read a reflected property (supports dotted paths like 'translation.x') on an actor component.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string"},"componentType":{"type":"string"},"property":{"type":"string"}},"required":["actorUuid","componentType","property"]})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                World     *world  = nullptr;
                const auto status = RequireWorld(world);
                if (!status) {
                    done(McpToolResult::FromError(status));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") ||
                    !args["actorUuid"].IsString() || !args.HasMember("componentType") ||
                    !args["componentType"].IsString() || !args.HasMember("property") ||
                    !args["property"].IsString()) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST, "expected string arguments 'actorUuid', 'componentType', 'property'")));
                    return;
                }
                const Uuid id = Uuid::CreateFromString(args["actorUuid"].GetString());
                auto      *actor = static_cast<bool>(id) ? world->GetActorByUuid(id) : nullptr;
                if (actor == nullptr) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found")));
                    return;
                }
                auto *comp = FindComponentByTypeName(*actor, args["componentType"].GetString());
                if (comp == nullptr) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "component not found")));
                    return;
                }

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                JsonValue           valJson;
                const auto          rStatus = ReadComponentPropertyJson(*comp, args["property"].GetString(), valJson, alloc);
                if (!rStatus) {
                    done(McpToolResult::FromError(rStatus));
                    return;
                }
                AddStr(doc, "actorUuid", id.ToString(), alloc);
                AddStr(doc, "componentType", args["componentType"].GetString(), alloc);
                AddStr(doc, "property", args["property"].GetString(), alloc);
                doc.AddMember("value", valJson, alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: component_set_property (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "component_set_property";
            desc.description = "Write a reflected component property inside an undoable CommandService transaction.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string"},"componentType":{"type":"string"},"property":{"type":"string"},"value":{}},"required":["actorUuid","componentType","property","value"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                World     *world    = nullptr;
                const auto wStatus  = RequireEditableWorld(services, world);
                if (!wStatus) {
                    done(McpToolResult::FromError(wStatus));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") ||
                    !args["actorUuid"].IsString() || !args.HasMember("componentType") ||
                    !args["componentType"].IsString() || !args.HasMember("property") ||
                    !args["property"].IsString() || !args.HasMember("value")) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST,
                        "expected 'actorUuid', 'componentType', 'property', and 'value'")));
                    return;
                }

                const Uuid id    = Uuid::CreateFromString(args["actorUuid"].GetString());
                auto      *actor = static_cast<bool>(id) ? world->GetActorByUuid(id) : nullptr;
                if (actor == nullptr) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found")));
                    return;
                }
                const std::string compTypeName = args["componentType"].GetString();
                auto             *comp         = FindComponentByTypeName(*actor, compTypeName);
                if (comp == nullptr) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "component not found")));
                    return;
                }

                ResolvedComponentTarget target;
                const auto rStatus = ResolveComponentMemberTarget(*comp, args["property"].GetString(), target);
                if (!rStatus) {
                    done(McpToolResult::FromError(rStatus));
                    return;
                }

                auto                 ownerObj = script::ScriptObject::BorrowMutable(target.ownerPtr, target.ownerType);
                script::ScriptObject currentMember;
                const auto           gDiag = script::ScriptReflectionBridge::GetMember(ownerObj, target.topField, currentMember);
                if (!gDiag) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, gDiag.message)));
                    return;
                }

                Any oldTopAny = currentMember.ToAny();
                if (!oldTopAny) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to snapshot previous property value")));
                    return;
                }

                Any newTopAny;
                if (target.subField.empty()) {
                    const auto cStatus = JsonValueToAny(args["value"], currentMember.Info(), newTopAny);
                    if (!cStatus) {
                        done(McpToolResult::FromError(cStatus));
                        return;
                    }
                } else {
                    auto                 copyObj = script::ScriptObject::FromOwned(oldTopAny);
                    script::ScriptObject subMember;
                    const auto           subGet = script::ScriptReflectionBridge::GetMember(copyObj, target.subField, subMember);
                    if (!subGet) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, subGet.message)));
                        return;
                    }
                    Any        newSubAny;
                    const auto cStatus = JsonValueToAny(args["value"], subMember.Info(), newSubAny);
                    if (!cStatus) {
                        done(McpToolResult::FromError(cStatus));
                        return;
                    }
                    const auto setDiag = script::ScriptReflectionBridge::SetMember(copyObj, target.subField, newSubAny);
                    if (!setDiag) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, setDiag.message)));
                        return;
                    }
                    newTopAny = copyObj.ToAny();
                }

                auto &cmdSvc = editor::EditorCore::GetCommandService();
                if (auto *sceneDoc = ResolveEditableSceneDocument(services); sceneDoc != nullptr) {
                    bool        executed = false;
                    std::string errMsg;
                    if (auto *propSource = sceneDoc->GetPropertySource(); propSource != nullptr) {
                        for (const auto &obj : propSource->Resolve(id)) {
                            if (!obj.type || !obj.type->info) {
                                continue;
                            }
                            for (const auto &desc : editor::PropertyModel::BuildDescriptors(obj)) {
                                if ((desc.GetCategory() == compTypeName || obj.category == compTypeName) && desc.GetName() == target.topField) {
                                    cmdSvc.BeginTransaction("MCP: component_set_property");
                                    executed = cmdSvc.Execute(propSource->MakeEditCommand(id, desc, newTopAny));
                                    cmdSvc.EndTransaction();
                                    if (!executed) {
                                        errMsg = sceneDoc->GetLastError();
                                    }
                                    goto mcp_prop_done;
                                }
                            }
                        }
                    }
                    // Fallback for TransformComponent local transform edits via MakeTransformCommand.
                    if (compTypeName == "TransformComponent") {
                        editor::SceneTransformState trState;
                        if (sceneDoc->ReadTransform(id, trState)) {
                            Transform after = trState.local;
                            if (target.topField == "local") {
                                if (const auto *tVal = newTopAny.GetAsConst<Transform>()) {
                                    after = *tVal;
                                }
                            } else if (target.topField == "translation") {
                                if (const auto *v = newTopAny.GetAsConst<Vector3>()) {
                                    after.translation = *v;
                                }
                            } else if (target.topField == "scale") {
                                if (const auto *v = newTopAny.GetAsConst<Vector3>()) {
                                    after.scale = *v;
                                }
                            }
                            cmdSvc.BeginTransaction("MCP: component_set_property");
                            executed = cmdSvc.Execute(sceneDoc->MakeTransformCommand(trState, after));
                            cmdSvc.EndTransaction();
                            if (!executed) {
                                errMsg = sceneDoc->GetLastError();
                            }
                        }
                    }
                mcp_prop_done:
                    if (!executed) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INVALID_REQUEST, errMsg.empty() ? "property assignment rejected by scene document" : errMsg)));
                        return;
                    }
                    LOG_I(AUDIT_TAG, "tool=component_set_property actor=%s component=%s property=%s", id.ToString().c_str(),
                          compTypeName.c_str(), args["property"].GetString());
                    NotifyAfterEdit(services, "sky://world/actor/" + id.ToString());
                    rapidjson::Document doc(rapidjson::kObjectType);
                    auto               &alloc = doc.GetAllocator();
                    doc.AddMember("ok", true, alloc);
                    if (auto *liveActor = sceneDoc->GetWorld() ? sceneDoc->GetWorld()->GetActorByUuid(id) : nullptr) {
                        if (auto *liveComp = FindComponentByTypeName(*liveActor, compTypeName)) {
                            JsonValue updatedVal;
                            if (ReadComponentPropertyJson(*liveComp, args["property"].GetString(), updatedVal, alloc)) {
                                doc.AddMember("value", updatedVal, alloc);
                            }
                        }
                    }
                    done(McpToolResult::OkJson(ToJson(doc)));
                    return;
                }

                auto  cmd    = std::make_unique<McpComponentPropertyCommand>(world->GetRuntimeId(),
                                                                         id,
                                                                         compTypeName,
                                                                         target.topField,
                                                                         target.isPersistentData,
                                                                         std::move(oldTopAny),
                                                                         std::move(newTopAny));
                auto *rawCmd = cmd.get();
                cmdSvc.BeginTransaction("MCP: component_set_property");
                const bool executed = cmdSvc.Execute(std::move(cmd));
                cmdSvc.EndTransaction();
                if (!executed) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST,
                        rawCmd->GetLastError().empty() ? "property assignment rejected" : rawCmd->GetLastError())));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=component_set_property actor=%s component=%s property=%s",
                      id.ToString().c_str(), compTypeName.c_str(), args["property"].GetString());
                NotifyAfterEdit(services, "sky://world/actor/" + id.ToString());

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("ok", true, alloc);
                JsonValue updatedVal;
                if (ReadComponentPropertyJson(*comp, args["property"].GetString(), updatedVal, alloc)) {
                    doc.AddMember("value", updatedVal, alloc);
                }
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: editor_undo (Tier 1)
        {
            McpToolDesc desc;
            desc.name            = "editor_undo";
            desc.description     = "Undo the last CommandService transaction in the editor.";
            desc.inputSchemaJson = R"({"type":"object","properties":{}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                World     *world    = nullptr;
                const auto wStatus  = RequireEditableWorld(services, world);
                if (!wStatus) {
                    done(McpToolResult::FromError(wStatus));
                    return;
                }
                auto      &cmdSvc = editor::EditorCore::GetCommandService();
                const bool undone = cmdSvc.Undo();
                if (undone) {
                    LOG_I(AUDIT_TAG, "tool=editor_undo remainingUndo=%u", cmdSvc.GetUndoCount());
                    NotifyAfterEdit(services, "sky://world/hierarchy");
                }
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("undone", undone, alloc);
                doc.AddMember("canUndo", cmdSvc.CanUndo(), alloc);
                doc.AddMember("canRedo", cmdSvc.CanRedo(), alloc);
                doc.AddMember("undoCount", cmdSvc.GetUndoCount(), alloc);
                doc.AddMember("redoCount", cmdSvc.GetRedoCount(), alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: editor_redo (Tier 1)
        {
            McpToolDesc desc;
            desc.name            = "editor_redo";
            desc.description     = "Redo the last undone CommandService transaction in the editor.";
            desc.inputSchemaJson = R"({"type":"object","properties":{}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                World     *world    = nullptr;
                const auto wStatus  = RequireEditableWorld(services, world);
                if (!wStatus) {
                    done(McpToolResult::FromError(wStatus));
                    return;
                }
                auto      &cmdSvc = editor::EditorCore::GetCommandService();
                const bool redone = cmdSvc.Redo();
                if (redone) {
                    LOG_I(AUDIT_TAG, "tool=editor_redo remainingRedo=%u", cmdSvc.GetRedoCount());
                    NotifyAfterEdit(services, "sky://world/hierarchy");
                }
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("redone", redone, alloc);
                doc.AddMember("canUndo", cmdSvc.CanUndo(), alloc);
                doc.AddMember("canRedo", cmdSvc.CanRedo(), alloc);
                doc.AddMember("undoCount", cmdSvc.GetUndoCount(), alloc);
                doc.AddMember("redoCount", cmdSvc.GetRedoCount(), alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: world_save (Tier 1)
        {
            McpToolDesc desc;
            desc.name            = "world_save";
            desc.description     = "Save the active edit world via the host DocumentService.";
            desc.inputSchemaJson = R"({"type":"object","properties":{}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                World     *world    = nullptr;
                const auto wStatus  = RequireEditableWorld(services, world);
                if (!wStatus) {
                    done(McpToolResult::FromError(wStatus));
                    return;
                }
                if (!services.saveWorld) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::UNSUPPORTED, "world save callback is not bound by host")));
                    return;
                }
                std::string err;
                if (!services.saveWorld(err)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, err.empty() ? "world save failed" : err)));
                    return;
                }
                LOG_I(AUDIT_TAG, "tool=world_save ok=true");
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("saved", true, alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: asset_search (Tier 0)
        {
            McpToolDesc desc;
            desc.name        = "asset_search";
            desc.description = "Search registered source/generated assets in EditorAssetCatalog.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"type":{"type":"string","default":""},"query":{"type":"string","default":""},"mount":{"type":"string","default":""},"limit":{"type":"integer","minimum":1,"maximum":500,"default":100}}})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                std::string typeFilter;
                std::string queryFilter;
                std::string mountFilter;
                uint64_t    limit = 100;
                if (args.HasMember("type") && args["type"].IsString()) {
                    typeFilter = args["type"].GetString();
                }
                if (args.HasMember("query") && args["query"].IsString()) {
                    queryFilter = args["query"].GetString();
                }
                if (args.HasMember("mount") && args["mount"].IsString()) {
                    mountFilter = args["mount"].GetString();
                }
                if (args.HasMember("limit") && args["limit"].IsUint64()) {
                    limit = std::clamp<uint64_t>(args["limit"].GetUint64(), 1u, 500u);
                }

                auto *catalog = editor::GetEditorAssetCatalog();
                if (catalog == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "EditorAssetCatalog unavailable")));
                    return;
                }

                const auto          items = catalog->Gather(typeFilter);
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                JsonValue           arr(rapidjson::kArrayType);
                for (const auto &item : items) {
                    if (arr.Size() >= limit) {
                        break;
                    }
                    if (!mountFilter.empty() && item.mount != mountFilter) {
                        continue;
                    }
                    if (!queryFilter.empty() &&
                        !ContainsCaseInsensitive(item.name, queryFilter) &&
                        !ContainsCaseInsensitive(item.path, queryFilter)) {
                        continue;
                    }
                    JsonValue obj(rapidjson::kObjectType);
                    AddStr(obj, "uuid", item.uuid.ToString(), alloc);
                    AddStr(obj, "name", item.name, alloc);
                    AddStr(obj, "path", item.path, alloc);
                    AddStr(obj, "type", item.type, alloc);
                    AddStr(obj, "mount", item.mount, alloc);
                    obj.AddMember("writable", item.writable, alloc);
                    AddStr(obj, "cookState", CookStateToString(item.state), alloc);
                    if (!item.error.empty()) {
                        AddStr(obj, "cookError", item.error, alloc);
                    }
                    arr.PushBack(obj, alloc);
                }
                doc.AddMember("count", static_cast<uint64_t>(arr.Size()), alloc);
                doc.AddMember("assets", arr, alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: asset_cook (Tier 2)
        {
            McpToolDesc desc;
            desc.name        = "asset_cook";
            desc.description = "Enqueue an asset cook request (or cook-all) through AssetCookService without blocking.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"uuid":{"type":"string","default":""},"all":{"type":"boolean","default":false}}})";
            desc.requiredTier    = McpPermissionTier::ASSET_AND_CONSOLE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                auto *cookSvc = editor::AssetCookService::Get();
                if (cookSvc == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetCookService unavailable")));
                    return;
                }

                const bool cookAll = args.HasMember("all") && args["all"].IsBool() && args["all"].GetBool();
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                if (cookAll) {
                    cookSvc->RequestCookAll();
                    LOG_I(AUDIT_TAG, "tool=asset_cook scope=all");
                    doc.AddMember("queued", true, alloc);
                    doc.AddMember("all", true, alloc);
                    done(McpToolResult::OkJson(ToJson(doc)));
                    return;
                }

                if (!args.HasMember("uuid") || !args["uuid"].IsString() || args["uuid"].GetStringLength() == 0) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "specify either 'uuid' or 'all': true")));
                    return;
                }
                const Uuid id = Uuid::CreateFromString(args["uuid"].GetString());
                if (!static_cast<bool>(id)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid asset uuid")));
                    return;
                }
                cookSvc->RequestCook(id);
                LOG_I(AUDIT_TAG, "tool=asset_cook uuid=%s", id.ToString().c_str());
                doc.AddMember("queued", true, alloc);
                AddStr(doc, "uuid", id.ToString(), alloc);
                if (const auto *catalog = editor::EditorAssetCatalog::Get(); catalog != nullptr) {
                    AddStr(doc, "cookState", CookStateToString(catalog->GetCookState(id)), alloc);
                }
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: asset_mutate (Tier 2)
        {
            McpToolDesc desc;
            desc.name        = "asset_mutate";
            desc.description = "Perform writable-mount gated asset import/move/duplicate/delete via AssetMutationService.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"op":{"type":"string","enum":["import","move","duplicate","delete"]},"sourceFile":{"type":"string"},"from":{"type":"string"},"to":{"type":"string"},"uuid":{"type":"string"},"cook":{"type":"boolean","default":false}},"required":["op"]})";
            desc.requiredTier    = McpPermissionTier::ASSET_AND_CONSOLE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = true;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("op") || !args["op"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'op'")));
                    return;
                }
                auto *mutSvc = editor::AssetMutationService::Get();
                if (mutSvc == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable")));
                    return;
                }

                const std::string_view op(args["op"].GetString(), args["op"].GetStringLength());
                rapidjson::Document    doc(rapidjson::kObjectType);
                auto                  &alloc = doc.GetAllocator();

                if (op == "import") {
                    if (!args.HasMember("sourceFile") || !args["sourceFile"].IsString() ||
                        !args.HasMember("to") || !args["to"].IsString()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "import requires 'sourceFile' and 'to'")));
                        return;
                    }
                    const bool cook = args.HasMember("cook") && args["cook"].IsBool() && args["cook"].GetBool();
                    const Uuid id   = mutSvc->Import(args["sourceFile"].GetString(), args["to"].GetString(), cook);
                    if (!static_cast<bool>(id)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::CONFLICT_STATE, "asset import rejected or mount not writable")));
                        return;
                    }
                    LOG_I(AUDIT_TAG, "tool=asset_mutate op=import to=%s uuid=%s",
                          args["to"].GetString(), id.ToString().c_str());
                    AddStr(doc, "uuid", id.ToString(), alloc);
                    done(McpToolResult::OkJson(ToJson(doc)));
                    return;
                }

                if (op == "move") {
                    if (!args.HasMember("from") || !args["from"].IsString() ||
                        !args.HasMember("to") || !args["to"].IsString()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "move requires 'from' and 'to'")));
                        return;
                    }
                    if (!mutSvc->Move(args["from"].GetString(), args["to"].GetString())) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::CONFLICT_STATE, "asset move rejected or mount not writable")));
                        return;
                    }
                    LOG_I(AUDIT_TAG, "tool=asset_mutate op=move from=%s to=%s",
                          args["from"].GetString(), args["to"].GetString());
                    doc.AddMember("moved", true, alloc);
                    done(McpToolResult::OkJson(ToJson(doc)));
                    return;
                }

                if (op == "duplicate") {
                    if (!args.HasMember("from") || !args["from"].IsString() ||
                        !args.HasMember("to") || !args["to"].IsString()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "duplicate requires 'from' and 'to'")));
                        return;
                    }
                    const Uuid id = mutSvc->Duplicate(args["from"].GetString(), args["to"].GetString());
                    if (!static_cast<bool>(id)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::CONFLICT_STATE, "asset duplicate rejected or mount not writable")));
                        return;
                    }
                    LOG_I(AUDIT_TAG, "tool=asset_mutate op=duplicate to=%s uuid=%s",
                          args["to"].GetString(), id.ToString().c_str());
                    AddStr(doc, "uuid", id.ToString(), alloc);
                    done(McpToolResult::OkJson(ToJson(doc)));
                    return;
                }

                if (op == "delete") {
                    if (!args.HasMember("uuid") || !args["uuid"].IsString()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "delete requires 'uuid'")));
                        return;
                    }
                    const Uuid id = Uuid::CreateFromString(args["uuid"].GetString());
                    if (!static_cast<bool>(id)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid asset uuid")));
                        return;
                    }
                    const auto res = mutSvc->Delete(id);
                    if (!static_cast<bool>(res.status)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::CONFLICT_STATE, res.Describe())));
                        return;
                    }
                    LOG_I(AUDIT_TAG, "tool=asset_mutate op=delete uuid=%s", id.ToString().c_str());
                    doc.AddMember("deleted", true, alloc);
                    AddStr(doc, "uuid", id.ToString(), alloc);
                    done(McpToolResult::OkJson(ToJson(doc)));
                    return;
                }

                done(McpToolResult::FromError(
                    McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown asset_mutate op: " + std::string(op))));
            }) && ok;
        }

        // Tool: logs_query (Tier 0)
        {
            McpToolDesc desc;
            desc.name        = "logs_query";
            desc.description = "Query recent captured engine/editor log entries from LogService.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"level":{"type":"string","default":""},"tag":{"type":"string","default":""},"search":{"type":"string","default":""},"limit":{"type":"integer","minimum":1,"maximum":500,"default":100}}})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                if (services.logService == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::UNSUPPORTED, "LogService is not bound by host")));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                std::string levelFilter;
                std::string tagFilter;
                std::string searchFilter;
                uint64_t    limit = 100;
                if (args.HasMember("level") && args["level"].IsString()) {
                    levelFilter = args["level"].GetString();
                }
                if (args.HasMember("tag") && args["tag"].IsString()) {
                    tagFilter = args["tag"].GetString();
                }
                if (args.HasMember("search") && args["search"].IsString()) {
                    searchFilter = args["search"].GetString();
                }
                if (args.HasMember("limit") && args["limit"].IsUint64()) {
                    limit = std::clamp<uint64_t>(args["limit"].GetUint64(), 1u, 500u);
                }

                services.logService->Pump();
                const auto &entries = services.logService->GetVisibleEntries();

                std::vector<const editor::LogService::Entry *> matched;
                for (const auto &entry : entries) {
                    if (!levelFilter.empty() && ToLowerCopy(entry.level) != ToLowerCopy(levelFilter)) {
                        continue;
                    }
                    if (!tagFilter.empty() && !ContainsCaseInsensitive(entry.tag, tagFilter)) {
                        continue;
                    }
                    if (!searchFilter.empty() &&
                        !ContainsCaseInsensitive(entry.message, searchFilter) &&
                        !ContainsCaseInsensitive(entry.tag, searchFilter)) {
                        continue;
                    }
                    matched.push_back(&entry);
                }

                const size_t startIdx = matched.size() > limit ? matched.size() - static_cast<size_t>(limit) : 0;
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                JsonValue           arr(rapidjson::kArrayType);
                for (size_t i = startIdx; i < matched.size(); ++i) {
                    const auto *e = matched[i];
                    JsonValue   item(rapidjson::kObjectType);
                    AddStr(item, "tag", e->tag, alloc);
                    AddStr(item, "level", e->level, alloc);
                    AddStr(item, "message", e->message, alloc);
                    item.AddMember("timestamp", e->timestamp, alloc);
                    arr.PushBack(item, alloc);
                }
                doc.AddMember("count", static_cast<uint64_t>(arr.Size()), alloc);
                doc.AddMember("totalCaptured", static_cast<uint64_t>(services.logService->GetTotalCount()), alloc);
                doc.AddMember("entries", arr, alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: profiler_snapshot (Tier 0)
        {
            McpToolDesc desc;
            desc.name            = "profiler_snapshot";
            desc.description     = "Return latest frame CPU/GPU timing, pass counts, and cache/aliasing stats.";
            desc.inputSchemaJson = R"({"type":"object","properties":{}})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                if (services.profilerModel == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::UNSUPPORTED, "FrameProfilerModel is not bound by host")));
                    return;
                }
                const auto         *model  = services.profilerModel;
                const auto         &latest = model->Latest();
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();

                doc.AddMember("hasSamples", model->HasSamples(), alloc);
                doc.AddMember("sampleCount", model->SampleCount(), alloc);
                doc.AddMember("smoothedFps", static_cast<double>(model->SmoothedFps()), alloc);
                doc.AddMember("smoothedFrameMs", model->SmoothedFrameMs(), alloc);
                doc.AddMember("smoothedCpuMs", model->SmoothedCpuMs(), alloc);
                doc.AddMember("smoothedGpuMs", model->SmoothedGpuMs(), alloc);
                doc.AddMember("drawCalls", latest.drawCalls, alloc);
                doc.AddMember("computeDispatches", latest.computeDispatches, alloc);
                doc.AddMember("barriers", latest.barriers, alloc);
                doc.AddMember("livePasses", latest.livePasses, alloc);
                doc.AddMember("culledPasses", latest.culledPasses, alloc);
                doc.AddMember("psoHitRatePct",
                              editor::FrameProfilerModel::CacheHitRatePercent(latest.psoHits, latest.psoMisses),
                              alloc);
                doc.AddMember("aliasingSavingsPct",
                              editor::FrameProfilerModel::AliasingSavingsPercent(latest.transientLogicalBytes,
                                                                                 latest.transientPhysicalBytes),
                              alloc);

                JsonValue passes(rapidjson::kArrayType);
                for (const auto &p : latest.gpuPasses) {
                    JsonValue item(rapidjson::kObjectType);
                    AddStr(item, "label", p.label, alloc);
                    item.AddMember("gpuMs", p.gpuMs, alloc);
                    passes.PushBack(item, alloc);
                }
                doc.AddMember("gpuPasses", passes, alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: pie_control (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "pie_control";
            desc.description = "Control Play-In-Editor session state (play, pause, stop, status).";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"action":{"type":"string","enum":["play","pause","stop","status"]}},"required":["action"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                if (services.playSession == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::UNSUPPORTED, "PlaySession is not bound by host")));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("action") ||
                    !args["action"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'action'")));
                    return;
                }

                const std::string_view action(args["action"].GetString(), args["action"].GetStringLength());
                bool                   actionOk = true;
                if (action == "play") {
                    actionOk = services.playSession->Play();
                } else if (action == "pause") {
                    actionOk = services.playSession->Pause();
                } else if (action == "stop") {
                    actionOk = services.playSession->Stop();
                } else if (action != "status") {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown pie action: " + std::string(action))));
                    return;
                }

                if (!actionOk) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::CONFLICT_STATE, "PIE transition rejected: " + std::string(action))));
                    return;
                }
                if (action != "status") {
                    LOG_I(AUDIT_TAG, "tool=pie_control action=%.*s state=%.*s",
                          static_cast<int>(action.size()), action.data(),
                          static_cast<int>(PlayStateToString(services.playSession->GetState()).size()),
                          PlayStateToString(services.playSession->GetState()).data());
                    if (auto *r = McpRegistry::Get(); r != nullptr) {
                        r->NotifyResourceUpdated("sky://editor/state");
                    }
                }

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                AddStr(doc, "state", PlayStateToString(services.playSession->GetState()), alloc);
                doc.AddMember("time", static_cast<double>(services.playSession->GetTime()), alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: viewport_set_camera (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "viewport_set_camera";
            desc.description = "Update EditorCamera position, pivot, orientation, FOV, or focus point for a viewport.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"viewportId":{"type":"string","default":"viewport"},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"focusTarget":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"yaw":{"type":"number"},"pitch":{"type":"number"},"orbitDistance":{"type":"number"},"verticalFov":{"type":"number"}}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                if (!services.cameraResolver) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::UNSUPPORTED, "cameraResolver is not bound by host")));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                std::string viewportId = "viewport";
                if (args.HasMember("viewportId") && args["viewportId"].IsString()) {
                    viewportId = args["viewportId"].GetString();
                }
                auto *camera = services.cameraResolver(viewportId);
                if (camera == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::NOT_FOUND, "viewport camera not found: " + viewportId)));
                    return;
                }

                if (args.HasMember("position") && args["position"].IsArray() && args["position"].Size() == 3) {
                    const auto &p = args["position"];
                    if (p[0].IsNumber() && p[1].IsNumber() && p[2].IsNumber()) {
                        camera->position = Vector3(static_cast<float>(p[0].GetDouble()),
                                                   static_cast<float>(p[1].GetDouble()),
                                                   static_cast<float>(p[2].GetDouble()));
                    }
                }
                if (args.HasMember("yaw") && args["yaw"].IsNumber()) {
                    camera->yaw = static_cast<float>(args["yaw"].GetDouble());
                }
                if (args.HasMember("pitch") && args["pitch"].IsNumber()) {
                    camera->pitch = static_cast<float>(args["pitch"].GetDouble());
                }
                if (args.HasMember("orbitDistance") && args["orbitDistance"].IsNumber()) {
                    camera->orbitDistance = static_cast<float>(args["orbitDistance"].GetDouble());
                }
                if (args.HasMember("verticalFov") && args["verticalFov"].IsNumber()) {
                    camera->verticalFov = static_cast<float>(args["verticalFov"].GetDouble());
                }
                if (args.HasMember("focusTarget") && args["focusTarget"].IsArray() && args["focusTarget"].Size() == 3) {
                    const auto &f = args["focusTarget"];
                    if (f[0].IsNumber() && f[1].IsNumber() && f[2].IsNumber()) {
                        camera->Focus(Vector3(static_cast<float>(f[0].GetDouble()),
                                              static_cast<float>(f[1].GetDouble()),
                                              static_cast<float>(f[2].GetDouble())));
                    }
                }

                LOG_I(AUDIT_TAG, "tool=viewport_set_camera viewport=%s", viewportId.c_str());

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                AddStr(doc, "viewportId", viewportId, alloc);
                JsonValue pos(rapidjson::kArrayType);
                pos.PushBack(camera->position.x, alloc);
                pos.PushBack(camera->position.y, alloc);
                pos.PushBack(camera->position.z, alloc);
                doc.AddMember("position", pos, alloc);
                doc.AddMember("yaw", static_cast<double>(camera->yaw), alloc);
                doc.AddMember("pitch", static_cast<double>(camera->pitch), alloc);
                doc.AddMember("orbitDistance", static_cast<double>(camera->orbitDistance), alloc);
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: viewport_capture (Tier 0, async with safe teardown cancellation)
        {
            McpToolDesc desc;
            desc.name        = "viewport_capture";
            desc.description = "Capture a viewport frame asynchronously as base64-encoded PNG.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"viewportId":{"type":"string","default":"viewport"},"maxWidth":{"type":"integer","minimum":64,"maximum":4096,"default":1280}}})";
            desc.requiredTier    = McpPermissionTier::READ_ONLY;
            desc.readOnlyHint    = true;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;
            desc.isAsync         = true;

            ok = reg.RegisterTool(owner, std::move(desc), [stateWeak = std::weak_ptr<CaptureRegistry>(captureState)](const McpToolInvocation &inv, McpContinuation done) {
                const auto state = stateWeak.lock();
                if (state == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::CANCELLED, "editor MCP provider is shutting down")));
                    return;
                }
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                if (!services.captureViewport) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::UNSUPPORTED, "viewport capture callback is not bound by host")));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                std::string viewportId = "viewport";
                uint32_t    maxWidth   = 1280;
                if (args.HasMember("viewportId") && args["viewportId"].IsString()) {
                    viewportId = args["viewportId"].GetString();
                }
                if (args.HasMember("maxWidth") && args["maxWidth"].IsUint()) {
                    maxWidth = std::clamp<uint32_t>(args["maxWidth"].GetUint(), 64u, 4096u);
                }

                auto entry   = std::make_shared<PendingCapture>();
                entry->token = state->nextToken.fetch_add(1, std::memory_order_acq_rel);
                entry->done  = std::move(done);
                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    state->pending.emplace(entry->token, entry);
                }

                auto onCaptureComplete = [stateWeak, entry, viewportId](bool captureOk,
                                                                        std::string payloadOrErr,
                                                                        uint32_t width,
                                                                        uint32_t height) {
                    if (entry->completed.exchange(true, std::memory_order_acq_rel)) {
                        return;
                    }
                    if (const auto lockedState = stateWeak.lock(); lockedState != nullptr) {
                        std::lock_guard<std::mutex> lock(lockedState->mutex);
                        lockedState->pending.erase(entry->token);
                    }
                    if (!captureOk) {
                        entry->done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INTERNAL_ERROR,
                            payloadOrErr.empty() ? "viewport capture failed" : payloadOrErr)));
                        return;
                    }
                    rapidjson::Document doc(rapidjson::kObjectType);
                    auto               &alloc = doc.GetAllocator();
                    AddStr(doc, "viewportId", viewportId, alloc);
                    AddStr(doc, "mimeType", "image/png", alloc);
                    doc.AddMember("width", width, alloc);
                    doc.AddMember("height", height, alloc);
                    entry->done(McpToolResult::OkImage(std::move(payloadOrErr), "image/png", ToJson(doc)));
                };

                if (!services.captureViewport(viewportId, maxWidth, std::move(onCaptureComplete))) {
                    if (!entry->completed.exchange(true, std::memory_order_acq_rel)) {
                        {
                            std::lock_guard<std::mutex> lock(state->mutex);
                            state->pending.erase(entry->token);
                        }
                        entry->done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::NOT_FOUND, "viewport capture could not start")));
                    }
                }
            }) && ok;
        }

        return ok;
    }

    void McpEditorProvider::Unregister(McpRegistry &reg)
    {
        CancelPendingCaptures();
        reg.UnregisterByOwner(GetProviderId());
    }

} // namespace sky::mcp
