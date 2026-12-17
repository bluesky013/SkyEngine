//
// Private shared helpers, SceneDocument-first command routing, and direct-world fallback
// commands for McpEditorProvider tool modules (zero Aurora/USD/UI dependencies).
//

#pragma once

#include "McpJsonReflection.h"

#include <core/logger/Logger.h>
#include <core/math/Quaternion.h>
#include <core/math/Transform.h>
#include <core/util/Uuid.h>
#include <editor/core/EditorCore.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/extension/EditorHostServices.h>
#include <editor/core/play/PlaySession.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/PropertyChangeNotifier.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <mcp/McpRegistry.h>
#include <mcp/McpTypes.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <script/ScriptReflectionBridge.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sky::mcp::detail {

    inline constexpr const char *AUDIT_TAG = "McpAudit";

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

    inline void AddStr(JsonValue &obj, const char *key, std::string_view val, JsonAlloc &alloc)
    {
        JsonValue v;
        v.SetString(val.data(), static_cast<rapidjson::SizeType>(val.size()), alloc);
        obj.AddMember(rapidjson::StringRef(key), v, alloc);
    }

    inline std::string ToJson(const rapidjson::Document &doc)
    {
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        doc.Accept(writer);
        return std::string(buf.GetString(), buf.GetSize());
    }

    inline bool ParseObjectArgs(std::string_view jsonText, rapidjson::Document &doc)
    {
        if (jsonText.empty()) {
            doc.SetObject();
            return true;
        }
        doc.Parse(jsonText.data(), jsonText.size());
        return !doc.HasParseError() && doc.IsObject();
    }

    inline std::string ToLowerCopy(std::string_view text)
    {
        std::string out(text);
        std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return out;
    }

    inline bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle)
    {
        if (needle.empty()) {
            return true;
        }
        return ToLowerCopy(haystack).find(ToLowerCopy(needle)) != std::string::npos;
    }

    inline bool IsPieActive(const editor::EditorHostServices &services)
    {
        return services.playSession != nullptr && services.playSession->GetState() != editor::PlayState::Editing;
    }

    // Active editor scene resolution: prefers SceneDocument (e.g. LayeredSceneDocument) and falls back
    // to EditorWorldContext only for headless direct-world hosts without a SceneDocument.
    struct EditableSceneContext {
        editor::EditorHostServices services;
        editor::SceneDocument     *document    = nullptr;
        World                     *world       = nullptr;
        bool                       directWorld = false;

        World *CurrentWorld() const
        {
            if (document != nullptr && document->GetWorld() != nullptr) {
                return document->GetWorld();
            }
            return world;
        }

        bool UsesSceneDocumentCommands() const
        {
            return document != nullptr && !directWorld;
        }
    };

    inline McpStatus RequireReadableScene(EditableSceneContext &out)
    {
        out          = {};
        out.services = editor::EditorHostServiceRegistry::Get()->GetServices();
        if (out.services.getSceneDocument) {
            out.document = out.services.getSceneDocument();
        }
        if (out.document != nullptr && out.document->GetWorld() != nullptr) {
            out.world = out.document->GetWorld();
        } else if (auto *ctx = editor::EditorWorldContext::Get(); ctx != nullptr) {
            out.world = ctx->GetWorld();
        }
        if (out.world == nullptr) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "no active editor world");
        }
        return McpStatus::Success();
    }

    inline McpStatus RequireEditableScene(EditableSceneContext &out)
    {
        out          = {};
        out.services = editor::EditorHostServiceRegistry::Get()->GetServices();
        if (IsPieActive(out.services)) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "cannot mutate edit scene while Play-In-Editor is active");
        }
        if (out.services.getSceneDocument) {
            out.document = out.services.getSceneDocument();
        }
        if (out.document != nullptr) {
            if (out.document->IsReadOnly()) {
                const std::string reason = out.document->GetReadOnlyReason();
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        reason.empty() ? "active scene document is read-only" : reason);
            }
            out.world = out.document->GetWorld();
            if (out.world == nullptr) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "active scene document has no loaded world");
            }
            out.directWorld = out.document->AllowsDirectWorldEditing() && !out.document->SupportsStructureCommands();
            return McpStatus::Success();
        }

        auto *ctx = editor::EditorWorldContext::Get();
        if (ctx == nullptr || ctx->GetWorld() == nullptr) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "no active editor world");
        }
        if (!ctx->IsEditable()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "editor world is currently read-only");
        }
        out.world       = ctx->GetWorld();
        out.directWorld = true;
        return McpStatus::Success();
    }

    inline void BeginHostSceneEdit(const EditableSceneContext &ctx)
    {
        if (ctx.services.beforeSceneEdit) {
            ctx.services.beforeSceneEdit();
        }
    }

    inline void NotifyAfterEdit(const editor::EditorHostServices &, std::string_view resourceUri)
    {
        editor::EditorCore::GetPropertyChanges().Notify();
        if (!resourceUri.empty()) {
            if (auto *reg = McpRegistry::Get(); reg != nullptr) {
                reg->NotifyResourceUpdated(resourceUri);
            }
        }
    }

    inline void EndHostSceneEdit(const EditableSceneContext &ctx, bool rebuildBindings, std::string_view resourceUri)
    {
        if (ctx.services.afterSceneEdit) {
            ctx.services.afterSceneEdit(rebuildBindings);
        }
        NotifyAfterEdit(ctx.services, resourceUri);
    }

    inline World *ResolveBoundEditableWorld(const Uuid &expectedRuntimeId)
    {
        auto *ctx   = editor::EditorWorldContext::Get();
        auto *world = (ctx != nullptr && ctx->IsEditable()) ? ctx->GetWorld() : nullptr;
        if (world == nullptr || world->GetRuntimeId() != expectedRuntimeId) {
            return nullptr;
        }
        return world;
    }

    inline std::string ResolveComponentTypeName(const ComponentBase &comp)
    {
        if (const auto *node = GetTypeNode(comp.GetTypeId()); node != nullptr && node->info != nullptr) {
            return std::string(node->info->name);
        }
        return comp.GetTypeId().ToString();
    }

    inline bool ResolveComponentTypeId(std::string_view typeNameOrUuid, Uuid &outTypeId)
    {
        outTypeId = {};
        if (typeNameOrUuid.empty()) {
            return false;
        }
        if (auto *ctx = SerializationContext::Get(); ctx != nullptr) {
            if (const auto *node = ctx->FindType(typeNameOrUuid);
                node != nullptr && node->info != nullptr && static_cast<bool>(node->info->registeredId)) {
                outTypeId = node->info->registeredId;
                return true;
            }
        }
        if (const auto *factory = ComponentFactory::Get(); factory != nullptr) {
            for (const auto &entry : factory->GetAll()) {
                if (entry.second.name == typeNameOrUuid) {
                    outTypeId = entry.first;
                    return true;
                }
            }
        }
        const Uuid parsed = Uuid::CreateFromString(typeNameOrUuid);
        if (static_cast<bool>(parsed)) {
            if (const auto *factory = ComponentFactory::Get(); factory != nullptr && factory->Contains(parsed)) {
                outTypeId = parsed;
                return true;
            }
        }
        return false;
    }

    inline ComponentBase *FindComponentByTypeName(Actor &actor, std::string_view typeName)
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

    inline bool WouldCreateParentCycle(const Actor &child, const Actor *candidateParent)
    {
        if (candidateParent == nullptr) {
            return false;
        }
        if (candidateParent == &child || candidateParent->GetUuid() == child.GetUuid()) {
            return true;
        }
        std::unordered_set<const TransformComponent *> visited;
        const auto *cursor = candidateParent->GetComponent<TransformComponent>();
        while (cursor != nullptr) {
            if (!visited.insert(cursor).second) {
                return true;
            }
            if (cursor->GetActor() == &child ||
                (cursor->GetActor() != nullptr && cursor->GetActor()->GetUuid() == child.GetUuid())) {
                return true;
            }
            cursor = cursor->GetParent();
        }
        return false;
    }

    struct ResolvedComponentTarget {
        bool              isPersistentData = false;
        const TypeInfoRT *ownerType        = nullptr;
        void             *ownerPtr         = nullptr;
        std::string       topField;
        std::string       subField;
    };

    inline McpStatus ResolveComponentMemberTarget(ComponentBase           &comp,
                                                  std::string_view         propertyPath,
                                                  ResolvedComponentTarget &outTarget)
    {
        if (propertyPath.empty()) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "property path is empty");
        }
        const size_t dot   = propertyPath.find('.');
        outTarget.topField = dot == std::string_view::npos ? std::string(propertyPath)
                                                           : std::string(propertyPath.substr(0, dot));
        outTarget.subField = dot == std::string_view::npos ? std::string() : std::string(propertyPath.substr(dot + 1));

        if (const auto *pType = comp.GetPersistentDataType(); pType != nullptr && comp.GetPersistentData() != nullptr) {
            if (const auto *pNode = GetTypeNode(pType);
                pNode != nullptr && pNode->members.find(outTarget.topField) != pNode->members.end()) {
                outTarget.isPersistentData = true;
                outTarget.ownerType        = pType;
                outTarget.ownerPtr         = comp.GetPersistentData();
                return McpStatus::Success();
            }
        }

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

    inline McpStatus ReadComponentPropertyJson(ComponentBase   &comp,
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

    inline void SerializeActorSummary(const Actor &actor, JsonValue &outObj, JsonAlloc &alloc)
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

    inline void SerializeActorDetail(Actor &actor, JsonValue &outObj, JsonAlloc &alloc)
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
                auto      obj = script::ScriptObject::BorrowConst(comp->GetPersistentData(), pType);
                JsonValue props;
                if (ScriptObjectToJsonValue(obj, props, alloc) && props.IsObject()) {
                    cObj.AddMember("properties", props, alloc);
                }
            } else if (const auto *cNode = GetTypeNode(comp->GetTypeId());
                       cNode != nullptr && cNode->info != nullptr && comp->GetReflectedObject() != nullptr) {
                auto      obj = script::ScriptObject::BorrowConst(comp->GetReflectedObject(), cNode->info);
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

    inline bool TryParseVec3Array(const JsonValue &val, Vector3 &out)
    {
        if (!val.IsArray() || val.Size() != 3 || !val[0].IsNumber() || !val[1].IsNumber() || !val[2].IsNumber()) {
            return false;
        }
        out = Vector3(static_cast<float>(val[0].GetDouble()),
                      static_cast<float>(val[1].GetDouble()),
                      static_cast<float>(val[2].GetDouble()));
        return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
    }

    inline void RollbackExecutedCommands(std::vector<editor::UndoCommandPtr> &executed)
    {
        for (size_t i = executed.size(); i > 0; --i) {
            (void)executed[i - 1]->TryUndo();
        }
        executed.clear();
    }

    // Wraps an already-executed, validated command sequence into a single CommandService Undo/Redo step.
    // If CommandService rejects recording before TryDo() runs, the destructor rolls back all steps automatically.
    class McpPreExecutedBatchCommand final : public editor::UndoCommand {
    public:
        McpPreExecutedBatchCommand(std::string inName, std::vector<editor::UndoCommandPtr> inCommands)
            : UndoCommand(std::move(inName)), commands(std::move(inCommands)), initiallyApplied(true)
        {
        }

        ~McpPreExecutedBatchCommand() override
        {
            if (initiallyApplied && !commands.empty()) {
                RollbackExecutedCommands(commands);
            }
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
            if (initiallyApplied) {
                initiallyApplied = false;
                return true;
            }
            size_t done = 0;
            for (; done < commands.size(); ++done) {
                if (!commands[done]->TryDo()) {
                    while (done > 0) {
                        (void)commands[--done]->TryUndo();
                    }
                    return false;
                }
            }
            return true;
        }

        bool TryUndo() override
        {
            for (size_t i = commands.size(); i > 0; --i) {
                if (!commands[i - 1]->TryUndo()) {
                    for (size_t restore = i; restore < commands.size(); ++restore) {
                        (void)commands[restore]->TryDo();
                    }
                    return false;
                }
            }
            return true;
        }

    private:
        std::vector<editor::UndoCommandPtr> commands;
        bool                                initiallyApplied = true;
    };

    // Unified SceneDocument-first step executors (with direct-world fallback for headless World-only tests).
    McpStatus ExecuteActorCreateStep(const EditableSceneContext          &ctx,
                                     const JsonValue                     &args,
                                     const Uuid                          &parentUuid,
                                     std::vector<editor::UndoCommandPtr> &executed,
                                     Uuid                                &outCreatedUuid,
                                     std::string                         &outName);

    McpStatus ExecuteActorDeleteStep(const EditableSceneContext          &ctx,
                                     const Uuid                          &actorId,
                                     std::vector<editor::UndoCommandPtr> &executed);

    McpStatus ExecuteActorRenameStep(const EditableSceneContext          &ctx,
                                     const Uuid                          &actorId,
                                     std::string_view                     newName,
                                     std::vector<editor::UndoCommandPtr> &executed);

    McpStatus ExecuteActorAddComponentStep(const EditableSceneContext          &ctx,
                                           const Uuid                          &actorId,
                                           std::string_view                     compName,
                                           std::vector<editor::UndoCommandPtr> &executed);

    McpStatus ExecuteActorRemoveComponentStep(const EditableSceneContext          &ctx,
                                              const Uuid                          &actorId,
                                              std::string_view                     compName,
                                              std::vector<editor::UndoCommandPtr> &executed);

    McpStatus ExecuteActorSetParentStep(const EditableSceneContext          &ctx,
                                        const Uuid                          &actorId,
                                        const Uuid                          &parentUuid,
                                        bool                                 preserveWorld,
                                        std::vector<editor::UndoCommandPtr> &executed);

    McpStatus ExecuteActorDuplicateStep(const EditableSceneContext          &ctx,
                                        const Uuid                          &srcActorId,
                                        std::string_view                     requestedName,
                                        const Vector3                       &offset,
                                        bool                                 keepParent,
                                        std::vector<editor::UndoCommandPtr> &executed,
                                        Uuid                                &outNewUuid);

    McpStatus ExecuteComponentPropertyStep(const EditableSceneContext          &ctx,
                                           const Uuid                          &actorId,
                                           std::string_view                     compTypeName,
                                           std::string_view                     propertyPath,
                                           const JsonValue                     *jsonValue,
                                           bool                                 clearOpinion,
                                           std::vector<editor::UndoCommandPtr> &executed);

    bool RegisterSceneAuthoringTools(McpRegistry &reg, std::string_view owner);

} // namespace sky::mcp::detail
