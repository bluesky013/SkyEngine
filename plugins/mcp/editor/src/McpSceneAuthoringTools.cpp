//
// SceneDocument-first MCP scene authoring step executors, discovery resources,
// USD multi-layer collaboration tools, and atomic batch edits.
//

#include "McpEditorHelpers.h"

#include <core/archive/MemoryStreamArchive.h>
#include <editor/core/actor/EditorActorCreation.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sky::mcp::detail {

namespace {

    // ---- Direct-world fallback UndoCommands (used only when no SceneDocument is bound) ----

    class DirectActorCreateCommand final : public editor::UndoCommand {
    public:
        DirectActorCreateCommand(Uuid inWorldRuntimeId, std::unique_ptr<Actor> inActor, Uuid inParentUuid, std::string inLabel)
            : UndoCommand(std::move(inLabel))
            , worldRuntimeId(inWorldRuntimeId)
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

    private:
        Uuid                   worldRuntimeId;
        Uuid                   actorUuid;
        Uuid                   parentUuid;
        std::unique_ptr<Actor> detachedActor;
    };

    class DirectActorDeleteCommand final : public editor::UndoCommand {
    public:
        DirectActorDeleteCommand(Uuid inWorldRuntimeId, Uuid inActorUuid)
            : UndoCommand("MCP: actor_delete"), worldRuntimeId(inWorldRuntimeId), actorUuid(inActorUuid)
        {
        }

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }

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

    private:
        Uuid                   worldRuntimeId;
        Uuid                   actorUuid;
        Uuid                   parentUuid;
        std::unique_ptr<Actor> detachedActor;
    };

    class DirectActorRenameCommand final : public editor::UndoCommand {
    public:
        DirectActorRenameCommand(Uuid inWorldRuntimeId, Uuid inActorUuid, std::string inOldName, std::string inNewName)
            : UndoCommand("MCP: actor_rename")
            , worldRuntimeId(inWorldRuntimeId)
            , actorUuid(inActorUuid)
            , oldName(std::move(inOldName))
            , newName(std::move(inNewName))
        {
        }

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }

        bool TryDo() override { return SetName(newName); }
        bool TryUndo() override { return SetName(oldName); }

    private:
        bool SetName(const std::string &targetName)
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr) {
                return false;
            }
            actor->SetName(targetName);
            return true;
        }

        Uuid        worldRuntimeId;
        Uuid        actorUuid;
        std::string oldName;
        std::string newName;
    };

    class DirectActorAddComponentCommand final : public editor::UndoCommand {
    public:
        DirectActorAddComponentCommand(Uuid inWorldRuntimeId, Uuid inActorUuid, Uuid inTypeId, std::string inTypeName)
            : UndoCommand("MCP: actor_add_component")
            , worldRuntimeId(inWorldRuntimeId)
            , actorUuid(inActorUuid)
            , componentTypeId(inTypeId)
            , typeName(std::move(inTypeName))
        {
        }

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }

        bool TryDo() override
        {
            lastError.clear();
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr) {
                lastError = "actor no longer exists";
                return false;
            }
            if (actor->HasComponent(componentTypeId)) {
                lastError = "actor already has component: " + typeName;
                return false;
            }
            if (detachedComponent == nullptr) {
                detachedComponent = ComponentFactory::Get()->Create(componentTypeId);
                if (detachedComponent == nullptr) {
                    lastError = "component factory failed to create: " + typeName;
                    return false;
                }
            }
            if (!actor->AttachComponent(detachedComponent)) {
                lastError = actor->GetLastError().empty() ? ("failed to attach component: " + typeName) : actor->GetLastError();
                return false;
            }
            return true;
        }

        bool TryUndo() override
        {
            lastError.clear();
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr) {
                lastError = "actor no longer exists";
                return false;
            }
            detachedComponent = actor->DetachComponent(componentTypeId);
            if (detachedComponent == nullptr) {
                lastError = actor->GetLastError().empty() ? ("failed to detach component: " + typeName) : actor->GetLastError();
                return false;
            }
            return true;
        }

        const std::string &GetLastError() const { return lastError; }

    private:
        Uuid                worldRuntimeId;
        Uuid                actorUuid;
        Uuid                componentTypeId;
        std::string         typeName;
        Actor::ComponentPtr detachedComponent;
        std::string         lastError;
    };

    class DirectActorRemoveComponentCommand final : public editor::UndoCommand {
    public:
        DirectActorRemoveComponentCommand(Uuid inWorldRuntimeId, Uuid inActorUuid, Uuid inTypeId, std::string inTypeName)
            : UndoCommand("MCP: actor_remove_component")
            , worldRuntimeId(inWorldRuntimeId)
            , actorUuid(inActorUuid)
            , componentTypeId(inTypeId)
            , typeName(std::move(inTypeName))
        {
        }

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }

        bool TryDo() override
        {
            lastError.clear();
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr) {
                lastError = "actor no longer exists";
                return false;
            }
            detachedComponent = actor->DetachComponent(componentTypeId);
            if (detachedComponent == nullptr) {
                lastError = actor->GetLastError().empty() ? ("failed to remove component: " + typeName) : actor->GetLastError();
                return false;
            }
            return true;
        }

        bool TryUndo() override
        {
            lastError.clear();
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            if (actor == nullptr || detachedComponent == nullptr) {
                lastError = "cannot restore removed component";
                return false;
            }
            if (!actor->AttachComponent(detachedComponent)) {
                lastError = actor->GetLastError().empty() ? ("failed to restore component: " + typeName) : actor->GetLastError();
                return false;
            }
            return true;
        }

        const std::string &GetLastError() const { return lastError; }

    private:
        Uuid                worldRuntimeId;
        Uuid                actorUuid;
        Uuid                componentTypeId;
        std::string         typeName;
        Actor::ComponentPtr detachedComponent;
        std::string         lastError;
    };

    class DirectActorSetParentCommand final : public editor::UndoCommand {
    public:
        DirectActorSetParentCommand(Uuid inWorldRuntimeId, Uuid inActorUuid, Uuid inNewParentUuid, bool inPreserveWorld)
            : UndoCommand("MCP: actor_set_parent")
            , worldRuntimeId(inWorldRuntimeId)
            , actorUuid(inActorUuid)
            , newParentUuid(inNewParentUuid)
            , preserveWorld(inPreserveWorld)
        {
        }

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }

        bool TryDo() override
        {
            lastError.clear();
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            auto *trans = actor != nullptr ? actor->GetComponent<TransformComponent>() : nullptr;
            if (trans == nullptr) {
                lastError = "actor or TransformComponent unavailable";
                return false;
            }
            Actor *newParent = nullptr;
            if (static_cast<bool>(newParentUuid)) {
                newParent = world->GetActorByUuid(newParentUuid);
                if (newParent == nullptr || newParent->GetComponent<TransformComponent>() == nullptr) {
                    lastError = "parent actor or TransformComponent not found";
                    return false;
                }
                if (WouldCreateParentCycle(*actor, newParent)) {
                    lastError = "cannot set parent: hierarchy cycle detected";
                    return false;
                }
            }
            if (!hasSnapshot) {
                oldParentUuid = {};
                if (auto *oldParentTrans = trans->GetParent(); oldParentTrans != nullptr && oldParentTrans->GetActor() != nullptr) {
                    oldParentUuid = oldParentTrans->GetActor()->GetUuid();
                }
                oldLocalTransform = trans->GetLocalTransform();
                hasSnapshot       = true;
            }
            if (preserveWorld) {
                actor->SetParent(newParent);
            } else {
                Actor *oldActor = trans->GetParent() != nullptr ? trans->GetParent()->GetActor() : nullptr;
                auto  *pTrans   = newParent != nullptr ? newParent->GetComponent<TransformComponent>() : nullptr;
                trans->SetParentPreserveLocal(pTrans);
                ActorEvent::BroadCast(actor, &IActorEvent::OnParentChanged, oldActor, newParent);
            }
            return true;
        }

        bool TryUndo() override
        {
            lastError.clear();
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            auto *trans = actor != nullptr ? actor->GetComponent<TransformComponent>() : nullptr;
            if (trans == nullptr || !hasSnapshot) {
                lastError = "cannot restore previous parent";
                return false;
            }
            Actor *oldParent = static_cast<bool>(oldParentUuid) ? world->GetActorByUuid(oldParentUuid) : nullptr;
            if (static_cast<bool>(oldParentUuid) && oldParent == nullptr) {
                lastError = "previous parent actor no longer exists";
                return false;
            }
            Actor *curParent = trans->GetParent() != nullptr ? trans->GetParent()->GetActor() : nullptr;
            auto  *pTrans    = oldParent != nullptr ? oldParent->GetComponent<TransformComponent>() : nullptr;
            trans->SetParentPreserveLocal(pTrans);
            trans->SetLocalTransform(oldLocalTransform);
            ActorEvent::BroadCast(actor, &IActorEvent::OnParentChanged, curParent, oldParent);
            return true;
        }

        const std::string &GetLastError() const { return lastError; }

    private:
        Uuid        worldRuntimeId;
        Uuid        actorUuid;
        Uuid        newParentUuid;
        Uuid        oldParentUuid;
        Transform   oldLocalTransform;
        bool        preserveWorld = true;
        bool        hasSnapshot   = false;
        std::string lastError;
    };

    class DirectComponentPropertyCommand final : public editor::UndoCommand {
    public:
        DirectComponentPropertyCommand(Uuid        inWorldRuntimeId,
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

        void Do() override { (void)TryDo(); }
        void Undo() override { (void)TryUndo(); }
        bool TryDo() override { return ApplyValue(newValue); }
        bool TryUndo() override { return ApplyValue(oldValue); }
        const std::string &GetLastError() const { return lastError; }

    private:
        bool ApplyValue(const Any &val)
        {
            auto *world = ResolveBoundEditableWorld(worldRuntimeId);
            auto *actor = world != nullptr ? world->GetActorByUuid(actorUuid) : nullptr;
            auto *comp  = actor != nullptr ? FindComponentByTypeName(*actor, compTypeName) : nullptr;
            if (comp == nullptr) {
                lastError = "actor or component no longer exists";
                return false;
            }
            if (isPersistent) {
                return comp->SetPersistentField(topField, val, &lastError);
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

    bool PopulateExpectedState(editor::SceneDocument &doc, const Uuid &actorId, editor::SceneTransformState &out)
    {
        if (doc.ReadTransform(actorId, out)) {
            return true;
        }
        auto *world = doc.GetWorld();
        auto *actor = world != nullptr ? world->GetActorByUuid(actorId) : nullptr;
        if (actor == nullptr) {
            return false;
        }
        out             = {};
        out.entity      = actorId;
        out.incarnation = actor->GetIncarnation();
        out.revision    = doc.GetEditRevision();
        if (const auto *trans = actor->GetComponent<TransformComponent>();
            trans != nullptr && trans->GetParent() != nullptr && trans->GetParent()->GetActor() != nullptr) {
            out.parent = trans->GetParent()->GetActor()->GetUuid();
        }
        return true;
    }

    McpStatus RunAndPush(editor::UndoCommandPtr cmd, std::vector<editor::UndoCommandPtr> &executed, std::string_view fallbackErr)
    {
        if (!cmd) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, std::string(fallbackErr));
        }
        if (!cmd->TryDo()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, std::string(fallbackErr));
        }
        executed.push_back(std::move(cmd));
        return McpStatus::Success();
    }

    McpStatus CommitSingleStepBatch(const EditableSceneContext          &ctx,
                                    const std::string                   &label,
                                    std::vector<editor::UndoCommandPtr> &executed,
                                    bool                                 rebuildBindings,
                                    std::string_view                     notifyUri)
    {
        if (executed.empty()) {
            return McpStatus::Success();
        }
        auto      &cmdSvc = editor::EditorCore::GetCommandService();
        const bool pushed = cmdSvc.Execute(std::make_unique<McpPreExecutedBatchCommand>(label, std::move(executed)));
        if (!pushed) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to record transaction in CommandService");
        }
        EndHostSceneEdit(ctx, rebuildBindings, notifyUri);
        return McpStatus::Success();
    }

    McpStatus BuildDirectPreparedActor(const JsonValue &args, std::unique_ptr<Actor> &outActor, std::string &outName)
    {
        outActor.reset();
        const bool hasExplicitName = args.HasMember("name") && args["name"].IsString() && args["name"].GetStringLength() > 0;
        outName                    = hasExplicitName ? std::string(args["name"].GetString()) : "Actor";

        auto newActor = std::make_unique<Actor>(Uuid::Create());
        newActor->SetName(outName);

        if (args.HasMember("creatorId") && args["creatorId"].IsString() && args["creatorId"].GetStringLength() > 0) {
            const std::string creatorId = args["creatorId"].GetString();
            const auto        creator   = editor::EditorActorCreation::Get()->Find(creatorId);
            if (!creator || !creator->create) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown actor creatorId: " + creatorId);
            }
            if (!creator->create(*newActor)) {
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "actor creator failed: " + creatorId);
            }
            if (hasExplicitName) {
                newActor->SetName(outName);
            } else {
                outName = newActor->GetName();
            }
        }

        auto *trans = newActor->GetComponent<TransformComponent>();
        if (trans == nullptr) {
            trans = newActor->AddComponent<TransformComponent>();
        }
        if (args.HasMember("translation")) {
            Vector3 t = VEC3_ZERO;
            if (!TryParseVec3Array(args["translation"], t)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'translation' must be a 3-number array");
            }
            if (trans != nullptr) {
                trans->SetLocalTranslation(t);
            }
        }
        if (args.HasMember("rotationEuler")) {
            Vector3 r = VEC3_ZERO;
            if (!TryParseVec3Array(args["rotationEuler"], r)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'rotationEuler' must be a 3-number array");
            }
            if (trans != nullptr) {
                trans->SetLocalRotationEuler(r);
            }
        }
        if (args.HasMember("scale")) {
            Vector3 s = VEC3_ONE;
            if (!TryParseVec3Array(args["scale"], s)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'scale' must be a 3-number array");
            }
            if (trans != nullptr) {
                trans->SetLocalScale(s);
            }
        }
        if (args.HasMember("components")) {
            if (!args["components"].IsArray()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'components' must be an array of component type names");
            }
            for (rapidjson::SizeType i = 0; i < args["components"].Size(); ++i) {
                if (!args["components"][i].IsString()) {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'components' entries must be strings");
                }
                const std::string compName = args["components"][i].GetString();
                if (compName == "TransformComponent") {
                    continue;
                }
                Uuid typeId;
                if (!ResolveComponentTypeId(compName, typeId)) {
                    return McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown component type: " + compName);
                }
                if (!newActor->HasComponent(typeId) && newActor->AddComponent(typeId) == nullptr) {
                    return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to add component: " + compName);
                }
            }
        }

        outActor = std::move(newActor);
        return McpStatus::Success();
    }

    McpStatus ResolveActorUuidOrRef(std::string_view                              text,
                                    const std::unordered_map<std::string, Uuid>  &aliases,
                                    Uuid                                         &outUuid)
    {
        outUuid = {};
        if (text.empty()) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "empty actor uuid");
        }
        constexpr std::string_view kRefPrefix = "$ref:";
        if (text.size() > kRefPrefix.size() && text.substr(0, kRefPrefix.size()) == kRefPrefix) {
            const std::string alias(text.substr(kRefPrefix.size()));
            const auto        it = aliases.find(alias);
            if (it == aliases.end()) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown batch actor alias: " + alias);
            }
            outUuid = it->second;
            return McpStatus::Success();
        }
        const Uuid parsed = Uuid::CreateFromString(text);
        if (!static_cast<bool>(parsed)) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actor uuid: " + std::string(text));
        }
        outUuid = parsed;
        return McpStatus::Success();
    }

} // namespace

    McpStatus ExecuteActorCreateStep(const EditableSceneContext          &ctx,
                                     const JsonValue                     &args,
                                     const Uuid                          &parentUuid,
                                     std::vector<editor::UndoCommandPtr> &executed,
                                     Uuid                                &outCreatedUuid,
                                     std::string                         &outName)
    {
        outCreatedUuid = {};
        outName        = "Actor";

        auto *world = ctx.CurrentWorld();
        if (world == nullptr) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "no active world");
        }
        if (static_cast<bool>(parentUuid) && world->GetActorByUuid(parentUuid) == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "parent actor not found");
        }

        // Validate optional transform and component args up front before mutating anything.
        bool    hasT = false, hasR = false, hasS = false;
        Vector3 transVec = VEC3_ZERO, rotEuler = VEC3_ZERO, scaleVec = VEC3_ONE;
        if (args.HasMember("translation")) {
            if (!TryParseVec3Array(args["translation"], transVec)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'translation' must be a 3-number array");
            }
            hasT = true;
        }
        if (args.HasMember("rotationEuler")) {
            if (!TryParseVec3Array(args["rotationEuler"], rotEuler)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'rotationEuler' must be a 3-number array");
            }
            hasR = true;
        }
        if (args.HasMember("scale")) {
            if (!TryParseVec3Array(args["scale"], scaleVec)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'scale' must be a 3-number array");
            }
            hasS = true;
        }
        std::vector<std::string> requestedComponents;
        if (args.HasMember("components")) {
            if (!args["components"].IsArray()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'components' must be an array of strings");
            }
            for (rapidjson::SizeType i = 0; i < args["components"].Size(); ++i) {
                if (!args["components"][i].IsString()) {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'components' entries must be strings");
                }
                const std::string cName = args["components"][i].GetString();
                if (cName == "TransformComponent") {
                    continue;
                }
                Uuid typeId;
                if (!ResolveComponentTypeId(cName, typeId)) {
                    return McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown component type: " + cName);
                }
                requestedComponents.push_back(cName);
            }
        }

        if (ctx.UsesSceneDocumentCommands() && ctx.document->SupportsStructureCommands()) {
            auto *doc = ctx.document;
            if (args.HasMember("name") && args["name"].IsString() && args["name"].GetStringLength() > 0) {
                outName = args["name"].GetString();
            }
            std::string creatorId;
            if (args.HasMember("creatorId") && args["creatorId"].IsString() && args["creatorId"].GetStringLength() > 0) {
                creatorId = args["creatorId"].GetString();
                const auto allowed = doc->GetCreationTypes();
                if (!allowed.empty()) {
                    const bool known = std::any_of(allowed.begin(), allowed.end(), [&](const editor::SceneCreationType &t) {
                        return t.id == creatorId;
                    });
                    if (!known) {
                        std::string validList;
                        for (size_t i = 0; i < allowed.size(); ++i) {
                            if (i > 0) {
                                validList += ", ";
                            }
                            validList += allowed[i].id;
                        }
                        return McpStatus::Error(McpErrorCode::NOT_FOUND,
                                                "unknown SceneDocument creatorId: " + creatorId +
                                                    " (valid: " + (validList.empty() ? std::string("<none>") : validList) +
                                                    "; or omit creatorId and pass 'components')");
                    }
                }
            }

            editor::SceneStructureRequest req;
            req.operation     = editor::SceneStructureOperation::CREATE;
            req.parent        = parentUuid;
            req.createdEntity = Uuid::Create();
            req.name          = outName;
            req.creatorId     = creatorId;
            if (static_cast<bool>(parentUuid)) {
                if (auto *parentActor = world->GetActorByUuid(parentUuid); parentActor != nullptr) {
                    req.parentIncarnation = parentActor->GetIncarnation();
                }
            }

            if (!doc->CanStructure(req)) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        doc->GetLastError().empty() ? "scene document rejected actor creation" : doc->GetLastError());
            }
            const auto st = RunAndPush(doc->MakeStructureCommand(req), executed,
                                       doc->GetLastError().empty() ? "failed to create actor in scene document" : doc->GetLastError());
            if (!st) {
                return st;
            }
            outCreatedUuid = req.createdEntity;

            if (hasT || hasR || hasS) {
                editor::SceneTransformState trState;
                if (!doc->ReadTransform(outCreatedUuid, trState)) {
                    return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "created actor transform state unavailable");
                }
                Transform after = trState.local;
                if (hasT) {
                    after.translation = transVec;
                }
                if (hasR) {
                    after.rotation.FromEulerYZX(rotEuler);
                }
                if (hasS) {
                    after.scale = scaleVec;
                }
                const auto trSt = RunAndPush(doc->MakeTransformCommand(trState, after), executed,
                                             doc->GetLastError().empty() ? "failed to apply initial transform" : doc->GetLastError());
                if (!trSt) {
                    return trSt;
                }
            }

            for (const auto &cName : requestedComponents) {
                const auto compSt = ExecuteActorAddComponentStep(ctx, outCreatedUuid, cName, executed);
                if (!compSt) {
                    return compSt;
                }
            }
            return McpStatus::Success();
        }

        std::unique_ptr<Actor> newActor;
        const auto             prepSt = BuildDirectPreparedActor(args, newActor, outName);
        if (!prepSt) {
            return prepSt;
        }
        outCreatedUuid = newActor->GetUuid();
        return RunAndPush(std::make_unique<DirectActorCreateCommand>(
                              world->GetRuntimeId(), std::move(newActor), parentUuid, "MCP: actor_create"),
                          executed, "failed to attach actor to world");
    }

    McpStatus ExecuteActorDeleteStep(const EditableSceneContext          &ctx,
                                     const Uuid                          &actorId,
                                     std::vector<editor::UndoCommandPtr> &executed)
    {
        auto *world = ctx.CurrentWorld();
        if (world == nullptr || world->GetActorByUuid(actorId) == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found");
        }
        if (ctx.UsesSceneDocumentCommands() && ctx.document->SupportsStructureCommands()) {
            auto                         *doc = ctx.document;
            editor::SceneStructureRequest req;
            req.operation = editor::SceneStructureOperation::DELETE_SUBTREE;
            if (!PopulateExpectedState(*doc, actorId, req.expected) || !doc->CanStructure(req)) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        doc->GetLastError().empty() ? "scene document rejected actor delete" : doc->GetLastError());
            }
            return RunAndPush(doc->MakeStructureCommand(req), executed,
                              doc->GetLastError().empty() ? "failed to delete actor" : doc->GetLastError());
        }
        return RunAndPush(std::make_unique<DirectActorDeleteCommand>(world->GetRuntimeId(), actorId),
                          executed, "failed to delete actor");
    }

    McpStatus ExecuteActorRenameStep(const EditableSceneContext          &ctx,
                                     const Uuid                          &actorId,
                                     std::string_view                     newName,
                                     std::vector<editor::UndoCommandPtr> &executed)
    {
        if (newName.empty()) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "new actor name must not be empty");
        }
        auto *world = ctx.CurrentWorld();
        auto *actor = world != nullptr ? world->GetActorByUuid(actorId) : nullptr;
        if (actor == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found");
        }
        if (ctx.UsesSceneDocumentCommands() && ctx.document->SupportsStructureCommands()) {
            auto                         *doc = ctx.document;
            editor::SceneStructureRequest req;
            req.operation = editor::SceneStructureOperation::RENAME;
            req.name      = std::string(newName);
            if (!PopulateExpectedState(*doc, actorId, req.expected) || !doc->CanStructure(req)) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        doc->GetLastError().empty() ? "scene document rejected actor rename" : doc->GetLastError());
            }
            return RunAndPush(doc->MakeStructureCommand(req), executed,
                              doc->GetLastError().empty() ? "failed to rename actor" : doc->GetLastError());
        }
        return RunAndPush(std::make_unique<DirectActorRenameCommand>(
                              world->GetRuntimeId(), actorId, actor->GetName(), std::string(newName)),
                          executed, "failed to rename actor");
    }

    McpStatus ExecuteActorAddComponentStep(const EditableSceneContext          &ctx,
                                           const Uuid                          &actorId,
                                           std::string_view                     compName,
                                           std::vector<editor::UndoCommandPtr> &executed)
    {
        auto *world = ctx.CurrentWorld();
        auto *actor = world != nullptr ? world->GetActorByUuid(actorId) : nullptr;
        if (actor == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found");
        }
        Uuid typeId;
        if (!ResolveComponentTypeId(compName, typeId)) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "unknown component type: " + std::string(compName));
        }
        if (actor->HasComponent(typeId)) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "actor already has component: " + std::string(compName));
        }

        if (ctx.UsesSceneDocumentCommands()) {
            auto *doc = ctx.document;
            // Auto-enable any required world subsystems (matches WorldEditorState::CollectDependencies).
            if (const auto *info = ComponentFactory::Get()->Find(typeId); info != nullptr) {
                for (const auto &reqSub : info->requiredSubSystems) {
                    if (!WorldSubSystemRegistry::Get().IsRegistered(reqSub)) {
                        return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                                "required subsystem is unavailable: " + std::string(reqSub.GetStr()));
                    }
                    bool              enabled = false;
                    const std::string subStr(reqSub.GetStr());
                    if (!doc->IsSubSystemEnabled(subStr, enabled) || !enabled) {
                        const auto subSt = RunAndPush(doc->MakeSubSystemEnabledCommand(subStr, true), executed,
                                                      "failed to enable required subsystem: " + subStr);
                        if (!subSt) {
                            return subSt;
                        }
                    }
                }
            }
            world = ctx.CurrentWorld();
            actor = world != nullptr ? world->GetActorByUuid(actorId) : nullptr;
            if (actor == nullptr) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND, "actor unavailable after subsystem update");
            }
            editor::SceneComponentRequest req;
            req.operation     = editor::SceneComponentOperation::ADD;
            req.entity        = actorId;
            req.incarnation   = actor->GetIncarnation();
            req.componentType = typeId;
            req.revision      = doc->GetEditRevision();
            if (!doc->CanComponent(req)) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        doc->GetLastError().empty() ? ("scene document rejected adding component: " + std::string(compName))
                                                                    : doc->GetLastError());
            }
            return RunAndPush(doc->MakeComponentCommand(req), executed,
                              doc->GetLastError().empty() ? ("failed to add component: " + std::string(compName)) : doc->GetLastError());
        }

        auto  cmd    = std::make_unique<DirectActorAddComponentCommand>(world->GetRuntimeId(), actorId, typeId, std::string(compName));
        auto *rawCmd = cmd.get();
        if (!cmd->TryDo()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                    rawCmd->GetLastError().empty() ? "failed to add component" : rawCmd->GetLastError());
        }
        executed.push_back(std::move(cmd));
        return McpStatus::Success();
    }

    McpStatus ExecuteActorRemoveComponentStep(const EditableSceneContext          &ctx,
                                              const Uuid                          &actorId,
                                              std::string_view                     compName,
                                              std::vector<editor::UndoCommandPtr> &executed)
    {
        auto *world = ctx.CurrentWorld();
        auto *actor = world != nullptr ? world->GetActorByUuid(actorId) : nullptr;
        if (actor == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found");
        }
        auto *comp = FindComponentByTypeName(*actor, compName);
        if (comp == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "component not found on actor: " + std::string(compName));
        }
        const Uuid typeId = comp->GetTypeId();

        if (ctx.UsesSceneDocumentCommands()) {
            auto                         *doc = ctx.document;
            editor::SceneComponentRequest req;
            req.operation     = editor::SceneComponentOperation::REMOVE;
            req.entity        = actorId;
            req.incarnation   = actor->GetIncarnation();
            req.componentType = typeId;
            req.revision      = doc->GetEditRevision();
            if (!doc->CanComponent(req)) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        doc->GetLastError().empty() ? ("scene document rejected removing component: " + std::string(compName))
                                                                    : doc->GetLastError());
            }
            return RunAndPush(doc->MakeComponentCommand(req), executed,
                              doc->GetLastError().empty() ? ("failed to remove component: " + std::string(compName)) : doc->GetLastError());
        }

        auto  cmd    = std::make_unique<DirectActorRemoveComponentCommand>(world->GetRuntimeId(), actorId, typeId, std::string(compName));
        auto *rawCmd = cmd.get();
        if (!cmd->TryDo()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                    rawCmd->GetLastError().empty() ? "failed to remove component" : rawCmd->GetLastError());
        }
        executed.push_back(std::move(cmd));
        return McpStatus::Success();
    }

    McpStatus ExecuteActorSetParentStep(const EditableSceneContext          &ctx,
                                        const Uuid                          &actorId,
                                        const Uuid                          &parentUuid,
                                        bool                                 preserveWorld,
                                        std::vector<editor::UndoCommandPtr> &executed)
    {
        auto *world = ctx.CurrentWorld();
        auto *actor = world != nullptr ? world->GetActorByUuid(actorId) : nullptr;
        if (actor == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found");
        }
        Actor *parentActor = nullptr;
        if (static_cast<bool>(parentUuid)) {
            parentActor = world->GetActorByUuid(parentUuid);
            if (parentActor == nullptr) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND, "parent actor not found");
            }
            if (WouldCreateParentCycle(*actor, parentActor)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "cannot set parent: hierarchy cycle detected");
            }
        }

        if (ctx.UsesSceneDocumentCommands() && ctx.document->SupportsStructureCommands()) {
            auto                         *doc = ctx.document;
            editor::SceneStructureRequest req;
            req.operation = editor::SceneStructureOperation::REPARENT;
            req.parent    = parentUuid;
            if (parentActor != nullptr) {
                req.parentIncarnation = parentActor->GetIncarnation();
            }
            if (!PopulateExpectedState(*doc, actorId, req.expected)) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND, "actor state unavailable");
            }
            const Transform savedLocal = req.expected.local;
            if (!doc->CanStructure(req)) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        doc->GetLastError().empty()
                                            ? "scene document rejected reparent (actor may be defined in a weaker USD layer)"
                                            : doc->GetLastError());
            }
            const auto repSt = RunAndPush(doc->MakeStructureCommand(req), executed,
                                          doc->GetLastError().empty() ? "failed to reparent actor" : doc->GetLastError());
            if (!repSt) {
                return repSt;
            }
            if (!preserveWorld) {
                editor::SceneTransformState afterState;
                if (doc->ReadTransform(actorId, afterState)) {
                    const auto trSt = RunAndPush(doc->MakeTransformCommand(afterState, savedLocal), executed,
                                                 "failed to restore local transform after reparent");
                    if (!trSt) {
                        return trSt;
                    }
                }
            }
            return McpStatus::Success();
        }

        auto  cmd    = std::make_unique<DirectActorSetParentCommand>(world->GetRuntimeId(), actorId, parentUuid, preserveWorld);
        auto *rawCmd = cmd.get();
        if (!cmd->TryDo()) {
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                    rawCmd->GetLastError().empty() ? "failed to set parent" : rawCmd->GetLastError());
        }
        executed.push_back(std::move(cmd));
        return McpStatus::Success();
    }

    McpStatus ExecuteActorDuplicateStep(const EditableSceneContext          &ctx,
                                        const Uuid                          &srcActorId,
                                        std::string_view                     requestedName,
                                        const Vector3                       &offset,
                                        bool                                 keepParent,
                                        std::vector<editor::UndoCommandPtr> &executed,
                                        Uuid                                &outNewUuid)
    {
        outNewUuid  = {};
        auto *world = ctx.CurrentWorld();
        auto *src   = world != nullptr ? world->GetActorByUuid(srcActorId) : nullptr;
        if (src == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "source actor not found");
        }
        const std::string newName = requestedName.empty() ? (src->GetName() + "_Copy") : std::string(requestedName);

        if (ctx.UsesSceneDocumentCommands() && ctx.document->SupportsStructureCommands()) {
            auto                         *doc = ctx.document;
            editor::SceneStructureRequest req;
            req.operation     = editor::SceneStructureOperation::DUPLICATE_SUBTREE;
            req.createdEntity = Uuid::Create();
            req.name          = newName;
            if (!PopulateExpectedState(*doc, srcActorId, req.expected) || !doc->CanStructure(req)) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        doc->GetLastError().empty() ? "scene document rejected duplicate" : doc->GetLastError());
            }
            const auto dupSt = RunAndPush(doc->MakeStructureCommand(req), executed,
                                          doc->GetLastError().empty() ? "failed to duplicate actor" : doc->GetLastError());
            if (!dupSt) {
                return dupSt;
            }
            outNewUuid = req.createdEntity;

            // Some SceneDocument backends (e.g. UsdSceneDocument) auto-name duplicated prims; enforce requestedName explicitly.
            if (!requestedName.empty()) {
                if (auto *dupActor = ctx.CurrentWorld()->GetActorByUuid(outNewUuid);
                    dupActor != nullptr && dupActor->GetName() != requestedName) {
                    if (const auto renSt = ExecuteActorRenameStep(ctx, outNewUuid, requestedName, executed); !renSt) {
                        return renSt;
                    }
                }
            }

            if (!keepParent) {
                editor::SceneTransformState dupState;
                if (doc->ReadTransform(outNewUuid, dupState) && static_cast<bool>(dupState.parent)) {
                    const auto repSt = ExecuteActorSetParentStep(ctx, outNewUuid, Uuid{}, true, executed);
                    if (!repSt) {
                        return repSt;
                    }
                }
            }
            if (offset.x != 0.0f || offset.y != 0.0f || offset.z != 0.0f) {
                editor::SceneTransformState dupState;
                if (doc->ReadTransform(outNewUuid, dupState)) {
                    Transform after = dupState.local;
                    after.translation = after.translation + offset;
                    const auto trSt = RunAndPush(doc->MakeTransformCommand(dupState, after), executed,
                                                 "failed to apply duplicate offset");
                    if (!trSt) {
                        return trSt;
                    }
                }
            }
            return McpStatus::Success();
        }

        Uuid parentUuid;
        if (keepParent) {
            if (const auto *srcTrans = src->GetComponent<TransformComponent>();
                srcTrans != nullptr && srcTrans->GetParent() != nullptr && srcTrans->GetParent()->GetActor() != nullptr) {
                parentUuid = srcTrans->GetParent()->GetActor()->GetUuid();
            }
        }
        OMemoryArchive saveMem;
        {
            JsonOutputArchive outAr(saveMem);
            src->SaveJson(outAr);
        }
        rapidjson::Document serializedDoc;
        serializedDoc.Parse(saveMem.Data(), saveMem.Size());
        if (serializedDoc.HasParseError() || !serializedDoc.IsObject()) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to serialize source actor");
        }
        const Uuid        newUuid    = Uuid::Create();
        const std::string newUuidStr = newUuid.ToString();
        auto             &sAlloc     = serializedDoc.GetAllocator();
        if (serializedDoc.HasMember("uuid")) {
            serializedDoc["uuid"].SetString(newUuidStr.data(), static_cast<rapidjson::SizeType>(newUuidStr.size()), sAlloc);
        }
        if (serializedDoc.HasMember("name")) {
            serializedDoc["name"].SetString(newName.data(), static_cast<rapidjson::SizeType>(newName.size()), sAlloc);
        }
        const std::string patchedJson = ToJson(serializedDoc);

        auto             clone = std::make_unique<Actor>();
        IMemoryArchive   loadMem(patchedJson.data(), patchedJson.size());
        JsonInputArchive inAr(loadMem);
        std::string      loadErr;
        if (!clone->LoadJson(inAr, &loadErr)) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR,
                                    loadErr.empty() ? "failed to deserialize cloned actor" : loadErr);
        }
        if (auto *cloneTrans = clone->GetComponent<TransformComponent>(); cloneTrans != nullptr) {
            cloneTrans->SetLocalTranslation(cloneTrans->GetLocalTranslation() + offset);
        }
        outNewUuid = newUuid;
        return RunAndPush(std::make_unique<DirectActorCreateCommand>(
                              world->GetRuntimeId(), std::move(clone), parentUuid, "MCP: actor_duplicate"),
                          executed, "failed to attach duplicated actor");
    }

    McpStatus ExecuteComponentPropertyStep(const EditableSceneContext          &ctx,
                                           const Uuid                          &actorId,
                                           std::string_view                     compTypeName,
                                           std::string_view                     propertyPath,
                                           const JsonValue                     *jsonValue,
                                           bool                                 clearOpinion,
                                           std::vector<editor::UndoCommandPtr> &executed)
    {
        auto *world = ctx.CurrentWorld();
        auto *actor = world != nullptr ? world->GetActorByUuid(actorId) : nullptr;
        if (actor == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "actor not found");
        }
        auto *comp = FindComponentByTypeName(*actor, compTypeName);
        if (comp == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "component not found: " + std::string(compTypeName));
        }

        if (propertyPath.empty()) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "property path is empty");
        }
        const size_t      dot      = propertyPath.find('.');
        const std::string topField = dot == std::string_view::npos ? std::string(propertyPath)
                                                                   : std::string(propertyPath.substr(0, dot));
        const std::string subField = dot == std::string_view::npos ? std::string() : std::string(propertyPath.substr(dot + 1));

        // Preferred path: route through SceneDocument's IEditorPropertySource (e.g. UsdSceneDocument).
        if (ctx.document != nullptr && ctx.document->GetPropertySource() != nullptr) {
            auto *propSource = ctx.document->GetPropertySource();
            auto  objects    = propSource->Resolve(actorId);

            const editor::PropertyObject *matchedObj = nullptr;
            for (const auto &obj : objects) {
                if (obj.object == nullptr || obj.type == nullptr) {
                    continue;
                }
                const bool nameMatch = (obj.category == compTypeName) ||
                                       (obj.type->info != nullptr && obj.type->info->name == compTypeName) ||
                                       (obj.ownerTypeId == comp->GetTypeId());
                if (nameMatch) {
                    matchedObj = &obj;
                    break;
                }
            }
            if (matchedObj == nullptr) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND,
                                        "component property object not exposed by SceneDocument: " + std::string(compTypeName));
            }
            const auto memberIt = matchedObj->type->members.find(topField);
            if (memberIt == matchedObj->type->members.end()) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND,
                                        "property '" + topField + "' not found on component '" + std::string(compTypeName) + "'");
            }
            editor::PropertyDescriptor desc(matchedObj->object,
                                            &memberIt->second,
                                            topField,
                                            matchedObj->category.empty() ? std::string(compTypeName) : matchedObj->category,
                                            matchedObj->ownerTypeId,
                                            comp->GetTypeId());

            if (clearOpinion) {
                if (!subField.empty()) {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "clearOpinion applies to top-level properties only");
                }
                if (!propSource->CanClearOpinion(actorId, desc)) {
                    return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                            "property '" + topField + "' has no authored opinion in the active edit layer");
                }
                return RunAndPush(propSource->MakeClearOpinionCommand(actorId, desc), executed,
                                  ctx.document->GetLastError().empty() ? "failed to clear property opinion" : ctx.document->GetLastError());
            }

            if (jsonValue == nullptr) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected 'value' when clearOpinion is false");
            }
            if (!propSource->CanEditProperty(actorId, desc)) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE,
                                        "property '" + topField + "' is not editable in active SceneDocument");
            }

            Any newTopAny;
            if (subField.empty()) {
                const auto cStatus = JsonValueToAny(*jsonValue, desc.GetType(), newTopAny);
                if (!cStatus) {
                    return cStatus;
                }
            } else {
                Any curTopAny = desc.GetValue();
                if (!curTopAny) {
                    return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to snapshot property value");
                }
                auto                 copyObj = script::ScriptObject::FromOwned(curTopAny);
                script::ScriptObject subMember;
                const auto           subGet = script::ScriptReflectionBridge::GetMember(copyObj, subField, subMember);
                if (!subGet) {
                    return McpStatus::Error(McpErrorCode::NOT_FOUND, subGet.message);
                }
                Any        newSubAny;
                const auto cStatus = JsonValueToAny(*jsonValue, subMember.Info(), newSubAny);
                if (!cStatus) {
                    return cStatus;
                }
                const auto setDiag = script::ScriptReflectionBridge::SetMember(copyObj, subField, newSubAny);
                if (!setDiag) {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, setDiag.message);
                }
                newTopAny = copyObj.ToAny();
            }

            return RunAndPush(propSource->MakeEditCommand(actorId, desc, std::move(newTopAny)), executed,
                              ctx.document->GetLastError().empty() ? "SceneDocument rejected property edit" : ctx.document->GetLastError());
        }

        if (clearOpinion) {
            return McpStatus::Error(McpErrorCode::UNSUPPORTED, "clearOpinion requires a layered SceneDocument");
        }
        if (jsonValue == nullptr) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected 'value'");
        }

        // Direct-world fallback for headless World-only tests.
        ResolvedComponentTarget target;
        const auto              rStatus = ResolveComponentMemberTarget(*comp, propertyPath, target);
        if (!rStatus) {
            return rStatus;
        }
        auto                 ownerObj = script::ScriptObject::BorrowMutable(target.ownerPtr, target.ownerType);
        script::ScriptObject currentMember;
        const auto           gDiag = script::ScriptReflectionBridge::GetMember(ownerObj, target.topField, currentMember);
        if (!gDiag) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, gDiag.message);
        }
        Any oldTopAny = currentMember.ToAny();
        if (!oldTopAny) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to snapshot previous property value");
        }

        Any newTopAny;
        if (target.subField.empty()) {
            const auto cStatus = JsonValueToAny(*jsonValue, currentMember.Info(), newTopAny);
            if (!cStatus) {
                return cStatus;
            }
        } else {
            auto                 copyObj = script::ScriptObject::FromOwned(oldTopAny);
            script::ScriptObject subMember;
            const auto           subGet = script::ScriptReflectionBridge::GetMember(copyObj, target.subField, subMember);
            if (!subGet) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND, subGet.message);
            }
            Any        newSubAny;
            const auto cStatus = JsonValueToAny(*jsonValue, subMember.Info(), newSubAny);
            if (!cStatus) {
                return cStatus;
            }
            const auto setDiag = script::ScriptReflectionBridge::SetMember(copyObj, target.subField, newSubAny);
            if (!setDiag) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, setDiag.message);
            }
            newTopAny = copyObj.ToAny();
        }

        auto  cmd    = std::make_unique<DirectComponentPropertyCommand>(world->GetRuntimeId(),
                                                                     actorId,
                                                                     std::string(compTypeName),
                                                                     target.topField,
                                                                     target.isPersistentData,
                                                                     std::move(oldTopAny),
                                                                     std::move(newTopAny));
        auto *rawCmd = cmd.get();
        if (!cmd->TryDo()) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST,
                                    rawCmd->GetLastError().empty() ? "property assignment rejected" : rawCmd->GetLastError());
        }
        executed.push_back(std::move(cmd));
        return McpStatus::Success();
    }

    bool RegisterSceneAuthoringTools(McpRegistry &reg, std::string_view owner)
    {
        bool ok = true;

        // Resource: sky://scene/layers (Tier 0)
        {
            McpResourceDesc desc;
            desc.uri          = "sky://scene/layers";
            desc.name         = "Scene Layers & Document State";
            desc.description  = "Active SceneDocument path, read-only status, OpenUSD sublayers, and current edit layer.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                const auto          services = editor::EditorHostServiceRegistry::Get()->GetServices();
                auto               *doc      = services.getSceneDocument ? services.getSceneDocument() : nullptr;
                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();

                outDoc.AddMember("hasDocument", doc != nullptr, alloc);
                if (doc != nullptr) {
                    AddStr(outDoc, "path", doc->GetPath(), alloc);
                    outDoc.AddMember("readOnly", doc->IsReadOnly(), alloc);
                    if (doc->IsReadOnly()) {
                        AddStr(outDoc, "readOnlyReason", doc->GetReadOnlyReason(), alloc);
                    }
                    outDoc.AddMember("dirty", doc->IsDirty(), alloc);
                    outDoc.AddMember("allowsStructuralEditing", doc->AllowsStructuralEditing(), alloc);
                    outDoc.AddMember("allowsDirectWorldEditing", doc->AllowsDirectWorldEditing(), alloc);
                    outDoc.AddMember("allowsWorldConfiguration", doc->AllowsWorldConfiguration(), alloc);
                    AddStr(outDoc, "activeEditLayer", doc->GetActiveEditLayer(), alloc);

                    JsonValue layersArr(rapidjson::kArrayType);
                    for (const auto &lp : doc->GetLayerPaths()) {
                        JsonValue v;
                        v.SetString(lp.data(), static_cast<rapidjson::SizeType>(lp.size()), alloc);
                        layersArr.PushBack(v, alloc);
                    }
                    outDoc.AddMember("layers", layersArr, alloc);
                } else {
                    JsonValue emptyArr(rapidjson::kArrayType);
                    outDoc.AddMember("layers", emptyArr, alloc);
                }
                return McpResourceResult::Ok(req.uri, ToJson(outDoc));
            }) && ok;
        }

        // Resource: sky://editor/actor-creators (Tier 0)
        {
            McpResourceDesc desc;
            desc.uri          = "sky://editor/actor-creators";
            desc.name         = "Editor Actor Creators";
            desc.description  = "Valid creatorId presets for actor_create (SceneDocument creation types + EditorActorCreation tools).";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                const auto          services = editor::EditorHostServiceRegistry::Get()->GetServices();
                auto               *doc      = services.getSceneDocument ? services.getSceneDocument() : nullptr;
                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                JsonValue           arr(rapidjson::kArrayType);

                if (doc != nullptr && doc->SupportsStructureCommands()) {
                    auto docCreators = doc->GetCreationTypes();
                    std::sort(docCreators.begin(), docCreators.end(), [](const auto &a, const auto &b) {
                        return a.order != b.order ? a.order < b.order : a.id < b.id;
                    });
                    for (const auto &item : docCreators) {
                        JsonValue obj(rapidjson::kObjectType);
                        AddStr(obj, "id", item.id, alloc);
                        AddStr(obj, "label", item.label, alloc);
                        AddStr(obj, "group", item.group, alloc);
                        AddStr(obj, "source", "sceneDocument", alloc);
                        obj.AddMember("order", item.order, alloc);
                        arr.PushBack(obj, alloc);
                    }
                } else {
                    std::vector<std::shared_ptr<const editor::ActorCreation>> list;
                    for (const auto &entry : editor::EditorActorCreation::Get()->GetTools()) {
                        if (entry.second != nullptr) {
                            list.push_back(entry.second);
                        }
                    }
                    std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) {
                        return a->order != b->order ? a->order < b->order : a->id < b->id;
                    });
                    for (const auto &item : list) {
                        JsonValue obj(rapidjson::kObjectType);
                        AddStr(obj, "id", item->id, alloc);
                        AddStr(obj, "label", item->label, alloc);
                        AddStr(obj, "group", item->group, alloc);
                        AddStr(obj, "source", "editorCreation", alloc);
                        obj.AddMember("order", item->order, alloc);
                        arr.PushBack(obj, alloc);
                    }
                }
                outDoc.AddMember("count", static_cast<uint64_t>(arr.Size()), alloc);
                outDoc.AddMember("creators", arr, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(outDoc));
            }) && ok;
        }

        // Resource: sky://editor/component-types (Tier 0)
        {
            McpResourceDesc desc;
            desc.uri          = "sky://editor/component-types";
            desc.name         = "Registered Component Types";
            desc.description  = "All runtime component types registered in ComponentFactory with required subsystems and reflected data types.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                std::vector<const ComponentFactory::ComponentInfo *> list;
                const auto                                          *factory = ComponentFactory::Get();
                if (factory != nullptr) {
                    list.reserve(factory->GetAll().size());
                    for (const auto &entry : factory->GetAll()) {
                        list.push_back(&entry.second);
                    }
                }
                std::sort(list.begin(), list.end(), [](const auto *a, const auto *b) { return a->name < b->name; });

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                JsonValue           arr(rapidjson::kArrayType);
                for (const auto *info : list) {
                    JsonValue obj(rapidjson::kObjectType);
                    AddStr(obj, "name", info->name, alloc);
                    AddStr(obj, "typeId", info->typeId.ToString(), alloc);
                    AddStr(obj, "group", info->defaultGroup, alloc);
                    const TypeInfoRT *pType = factory != nullptr ? factory->GetPersistentDataType(info->typeId) : nullptr;
                    if (pType != nullptr && !pType->name.empty()) {
                        AddStr(obj, "persistentDataType", pType->name, alloc);
                    }
                    JsonValue reqSubs(rapidjson::kArrayType);
                    for (const auto &sub : info->requiredSubSystems) {
                        const auto sv = sub.GetStr();
                        JsonValue  svVal;
                        svVal.SetString(sv.data(), static_cast<rapidjson::SizeType>(sv.size()), alloc);
                        reqSubs.PushBack(svVal, alloc);
                    }
                    obj.AddMember("requiredSubSystems", reqSubs, alloc);
                    arr.PushBack(obj, alloc);
                }
                outDoc.AddMember("count", static_cast<uint64_t>(arr.Size()), alloc);
                outDoc.AddMember("components", arr, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(outDoc));
            }) && ok;
        }

        // Resource: sky://world/subsystems (Tier 0)
        {
            McpResourceDesc desc;
            desc.uri          = "sky://world/subsystems";
            desc.name         = "World SubSystems";
            desc.description  = "Attached IWorldSubSystem instances, SceneDocument subsystem enabled state, and WorldSubSystemRegistry entries.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                EditableSceneContext ctx;
                const auto           st = RequireReadableScene(ctx);
                if (!st) {
                    return McpResourceResult::FromError(req.uri, st);
                }

                std::vector<std::string> attachedNames;
                for (const auto &n : ctx.world->GetSubSystemNames()) {
                    attachedNames.emplace_back(n.GetStr());
                }
                std::sort(attachedNames.begin(), attachedNames.end());

                auto regNames = WorldSubSystemRegistry::Get().GetNames();
                std::sort(regNames.begin(), regNames.end(), [](const Name &a, const Name &b) {
                    return a.GetStr() < b.GetStr();
                });

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                JsonValue           attArr(rapidjson::kArrayType);
                for (const auto &s : attachedNames) {
                    JsonValue v;
                    v.SetString(s.data(), static_cast<rapidjson::SizeType>(s.size()), alloc);
                    attArr.PushBack(v, alloc);
                }
                outDoc.AddMember("attached", attArr, alloc);

                JsonValue regArr(rapidjson::kArrayType);
                for (const auto &n : regNames) {
                    JsonValue         obj(rapidjson::kObjectType);
                    const std::string nameStr(n.GetStr());
                    AddStr(obj, "name", nameStr, alloc);
                    obj.AddMember("attached", ctx.world->GetSubSystem(n) != nullptr, alloc);
                    if (ctx.document != nullptr) {
                        bool enabled = false;
                        if (ctx.document->IsSubSystemEnabled(nameStr, enabled)) {
                            obj.AddMember("enabledInDocument", enabled, alloc);
                        }
                    }
                    if (const auto *entry = WorldSubSystemRegistry::Get().GetRegistration(n);
                        entry != nullptr && entry->configType != nullptr && !entry->configType->name.empty()) {
                        AddStr(obj, "configType", entry->configType->name, alloc);
                    }
                    regArr.PushBack(obj, alloc);
                }
                outDoc.AddMember("registered", regArr, alloc);
                return McpResourceResult::Ok(req.uri, ToJson(outDoc));
            }) && ok;
        }

        // Tool: scene_layer_manage (Tier 1) — OpenUSD multi-layer AI collaboration via SceneDocument
        {
            McpToolDesc desc;
            desc.name = "scene_layer_manage";
            desc.description =
                "Manage layered SceneDocument sublayers (list, add_sublayer, set_active, save_active, reload_external), enabling isolated AI authoring in e.g. agent.usda.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"op":{"type":"string","enum":["list","add_sublayer","set_active","save_active","reload_external"]},"path":{"type":"string","default":""}},"required":["op"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("op") || !args["op"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'op'")));
                    return;
                }
                const std::string_view op(args["op"].GetString(), args["op"].GetStringLength());

                EditableSceneContext ctx;
                const auto           sStatus = op == "list" ? RequireReadableScene(ctx) : RequireEditableScene(ctx);
                if (!sStatus) {
                    done(McpToolResult::FromError(sStatus));
                    return;
                }
                if (ctx.document == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::UNSUPPORTED, "active host has no layered SceneDocument")));
                    return;
                }

                auto       *doc = ctx.document;
                std::string pathArg;
                if (args.HasMember("path") && args["path"].IsString()) {
                    pathArg = args["path"].GetString();
                }

                bool rebuildBindings = false;
                if (op == "add_sublayer") {
                    if (pathArg.empty()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "add_sublayer requires non-empty 'path'")));
                        return;
                    }
                    BeginHostSceneEdit(ctx);
                    if (!doc->AddSubLayer(pathArg)) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::CONFLICT_STATE, doc->GetLastError().empty() ? "failed to add sublayer" : doc->GetLastError())));
                        return;
                    }
                } else if (op == "set_active") {
                    if (pathArg.empty()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "set_active requires non-empty 'path'")));
                        return;
                    }
                    BeginHostSceneEdit(ctx);
                    if (!doc->SetActiveEditLayer(pathArg)) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::CONFLICT_STATE,
                            doc->GetLastError().empty() ? "failed to switch active edit layer" : doc->GetLastError())));
                        return;
                    }
                } else if (op == "save_active") {
                    BeginHostSceneEdit(ctx);
                    if (!doc->SaveActiveLayer()) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INTERNAL_ERROR,
                            doc->GetLastError().empty() ? "failed to save active layer" : doc->GetLastError())));
                        return;
                    }
                } else if (op == "reload_external") {
                    BeginHostSceneEdit(ctx);
                    if (!doc->ReloadExternalChanges()) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::CONFLICT_STATE,
                            doc->GetLastError().empty() ? "failed to reload external layer changes" : doc->GetLastError())));
                        return;
                    }
                    rebuildBindings = true;
                } else if (op != "list") {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown scene_layer_manage op: " + std::string(op))));
                    return;
                }

                if (op != "list") {
                    LOG_I(AUDIT_TAG, "tool=scene_layer_manage op=%.*s path=%s active=%s",
                          static_cast<int>(op.size()), op.data(), pathArg.c_str(), doc->GetActiveEditLayer().c_str());
                    EndHostSceneEdit(ctx, rebuildBindings, "sky://scene/layers");
                    if (rebuildBindings) {
                        NotifyAfterEdit(ctx.services, "sky://world/hierarchy");
                    }
                }

                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "op", op, alloc);
                AddStr(outDoc, "activeEditLayer", doc->GetActiveEditLayer(), alloc);
                outDoc.AddMember("dirty", doc->IsDirty(), alloc);
                JsonValue layersArr(rapidjson::kArrayType);
                for (const auto &lp : doc->GetLayerPaths()) {
                    JsonValue v;
                    v.SetString(lp.data(), static_cast<rapidjson::SizeType>(lp.size()), alloc);
                    layersArr.PushBack(v, alloc);
                }
                outDoc.AddMember("layers", layersArr, alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: actor_rename (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "actor_rename";
            desc.description = "Rename an actor through SceneDocument (or direct world) inside an undoable transaction.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string"},"name":{"type":"string"}},"required":["actorUuid","name"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto st = RequireEditableScene(ctx); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") || !args["actorUuid"].IsString() ||
                    !args.HasMember("name") || !args["name"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string arguments 'actorUuid' and 'name'")));
                    return;
                }
                const Uuid actorId = Uuid::CreateFromString(args["actorUuid"].GetString());
                if (!static_cast<bool>(actorId)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actorUuid")));
                    return;
                }

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr> executed;
                const auto st = ExecuteActorRenameStep(ctx, actorId, args["name"].GetString(), executed);
                if (!st) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(st));
                    return;
                }
                if (const auto cSt = CommitSingleStepBatch(ctx, "MCP: actor_rename", executed, true, "sky://world/hierarchy"); !cSt) {
                    done(McpToolResult::FromError(cSt));
                    return;
                }
                LOG_I(AUDIT_TAG, "tool=actor_rename actor=%s name=%s", actorId.ToString().c_str(), args["name"].GetString());
                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                if (auto *actor = ctx.CurrentWorld()->GetActorByUuid(actorId); actor != nullptr) {
                    JsonValue summary;
                    SerializeActorSummary(*actor, summary, alloc);
                    static_cast<JsonValue &>(outDoc) = std::move(summary);
                } else {
                    AddStr(outDoc, "uuid", actorId.ToString(), alloc);
                }
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: actor_add_component (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "actor_add_component";
            desc.description = "Add a registered component to an actor (auto-enabling required subsystems on SceneDocument) inside an undoable transaction.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string"},"componentType":{"type":"string"}},"required":["actorUuid","componentType"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto st = RequireEditableScene(ctx); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") || !args["actorUuid"].IsString() ||
                    !args.HasMember("componentType") || !args["componentType"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string arguments 'actorUuid' and 'componentType'")));
                    return;
                }
                const Uuid actorId = Uuid::CreateFromString(args["actorUuid"].GetString());
                if (!static_cast<bool>(actorId)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actorUuid")));
                    return;
                }

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr> executed;
                const auto st = ExecuteActorAddComponentStep(ctx, actorId, args["componentType"].GetString(), executed);
                if (!st) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(st));
                    return;
                }
                if (const auto cSt =
                        CommitSingleStepBatch(ctx, "MCP: actor_add_component", executed, true, "sky://world/actor/" + actorId.ToString());
                    !cSt) {
                    done(McpToolResult::FromError(cSt));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=actor_add_component actor=%s component=%s", actorId.ToString().c_str(), args["componentType"].GetString());
                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                if (auto *actor = ctx.CurrentWorld()->GetActorByUuid(actorId); actor != nullptr) {
                    JsonValue detail;
                    SerializeActorDetail(*actor, detail, alloc);
                    static_cast<JsonValue &>(outDoc) = std::move(detail);
                } else {
                    AddStr(outDoc, "uuid", actorId.ToString(), alloc);
                }
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: actor_remove_component (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "actor_remove_component";
            desc.description = "Remove a component from an actor inside an undoable transaction (preserves state/opinions for Undo).";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string"},"componentType":{"type":"string"}},"required":["actorUuid","componentType"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = true;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto st = RequireEditableScene(ctx); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") || !args["actorUuid"].IsString() ||
                    !args.HasMember("componentType") || !args["componentType"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string arguments 'actorUuid' and 'componentType'")));
                    return;
                }
                const Uuid actorId = Uuid::CreateFromString(args["actorUuid"].GetString());
                if (!static_cast<bool>(actorId)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actorUuid")));
                    return;
                }

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr> executed;
                const auto st = ExecuteActorRemoveComponentStep(ctx, actorId, args["componentType"].GetString(), executed);
                if (!st) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(st));
                    return;
                }
                if (const auto cSt = CommitSingleStepBatch(
                        ctx, "MCP: actor_remove_component", executed, true, "sky://world/actor/" + actorId.ToString());
                    !cSt) {
                    done(McpToolResult::FromError(cSt));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=actor_remove_component actor=%s component=%s", actorId.ToString().c_str(),
                      args["componentType"].GetString());
                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                outDoc.AddMember("removed", true, alloc);
                AddStr(outDoc, "actorUuid", actorId.ToString(), alloc);
                AddStr(outDoc, "componentType", args["componentType"].GetString(), alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: actor_set_parent (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "actor_set_parent";
            desc.description = "Reparent an actor (or unparent with empty/null parentUuid) through SceneDocument with cycle detection and Undo.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string"},"parentUuid":{"type":["string","null"],"default":""},"preserveWorldTransform":{"type":"boolean","default":true}},"required":["actorUuid"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto st = RequireEditableScene(ctx); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") || !args["actorUuid"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'actorUuid'")));
                    return;
                }
                const Uuid actorId = Uuid::CreateFromString(args["actorUuid"].GetString());
                if (!static_cast<bool>(actorId)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actorUuid")));
                    return;
                }
                Uuid parentId;
                if (args.HasMember("parentUuid") && !args["parentUuid"].IsNull()) {
                    if (!args["parentUuid"].IsString()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'parentUuid' must be a string or null")));
                        return;
                    }
                    if (args["parentUuid"].GetStringLength() > 0) {
                        parentId = Uuid::CreateFromString(args["parentUuid"].GetString());
                        if (!static_cast<bool>(parentId)) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid parentUuid")));
                            return;
                        }
                    }
                }
                const bool preserveWorld =
                    !args.HasMember("preserveWorldTransform") || !args["preserveWorldTransform"].IsBool() ||
                    args["preserveWorldTransform"].GetBool();

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr> executed;
                const auto st = ExecuteActorSetParentStep(ctx, actorId, parentId, preserveWorld, executed);
                if (!st) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(st));
                    return;
                }
                if (const auto cSt = CommitSingleStepBatch(ctx, "MCP: actor_set_parent", executed, true, "sky://world/hierarchy"); !cSt) {
                    done(McpToolResult::FromError(cSt));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=actor_set_parent actor=%s parent=%s", actorId.ToString().c_str(),
                      static_cast<bool>(parentId) ? parentId.ToString().c_str() : "<none>");
                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                if (auto *actor = ctx.CurrentWorld()->GetActorByUuid(actorId); actor != nullptr) {
                    JsonValue summary;
                    SerializeActorSummary(*actor, summary, alloc);
                    static_cast<JsonValue &>(outDoc) = std::move(summary);
                } else {
                    AddStr(outDoc, "uuid", actorId.ToString(), alloc);
                }
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: actor_duplicate (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "actor_duplicate";
            desc.description = "Duplicate an actor/subtree through SceneDocument (preserving composed USD sublayers or serialized components) with optional translation offset.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string"},"name":{"type":"string"},"offset":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"keepParent":{"type":"boolean","default":true}},"required":["actorUuid"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto st = RequireEditableScene(ctx); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") || !args["actorUuid"].IsString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'actorUuid'")));
                    return;
                }
                const Uuid srcId = Uuid::CreateFromString(args["actorUuid"].GetString());
                if (!static_cast<bool>(srcId)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actorUuid")));
                    return;
                }
                Vector3 offset = VEC3_ZERO;
                if (args.HasMember("offset") && !TryParseVec3Array(args["offset"], offset)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'offset' must be a 3-number array")));
                    return;
                }
                const bool        keepParent = !args.HasMember("keepParent") || !args["keepParent"].IsBool() || args["keepParent"].GetBool();
                const std::string reqName =
                    (args.HasMember("name") && args["name"].IsString()) ? std::string(args["name"].GetString()) : std::string{};

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr> executed;
                Uuid                                newUuid;
                const auto st = ExecuteActorDuplicateStep(ctx, srcId, reqName, offset, keepParent, executed, newUuid);
                if (!st) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(st));
                    return;
                }
                if (const auto cSt = CommitSingleStepBatch(ctx, "MCP: actor_duplicate", executed, true, "sky://world/hierarchy"); !cSt) {
                    done(McpToolResult::FromError(cSt));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=actor_duplicate src=%s dst=%s", srcId.ToString().c_str(), newUuid.ToString().c_str());
                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                if (auto *created = ctx.CurrentWorld()->GetActorByUuid(newUuid); created != nullptr) {
                    JsonValue detail;
                    SerializeActorDetail(*created, detail, alloc);
                    static_cast<JsonValue &>(outDoc) = std::move(detail);
                } else {
                    AddStr(outDoc, "uuid", newUuid.ToString(), alloc);
                }
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: world_subsystem_set_enabled (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "world_subsystem_set_enabled";
            desc.description = "Enable or disable a registered WorldSubSystem on the active SceneDocument (undoable).";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"name":{"type":"string"},"enabled":{"type":"boolean"}},"required":["name","enabled"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto st = RequireEditableScene(ctx); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                if (ctx.document == nullptr || !ctx.document->AllowsWorldConfiguration()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::UNSUPPORTED, "active scene does not support WorldSubSystem configuration")));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("name") || !args["name"].IsString() ||
                    args["name"].GetStringLength() == 0 || !args.HasMember("enabled") || !args["enabled"].IsBool()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string 'name' and boolean 'enabled'")));
                    return;
                }
                const std::string subName = args["name"].GetString();
                const bool        enabled = args["enabled"].GetBool();
                if (!WorldSubSystemRegistry::Get().IsRegistered(Name(subName.c_str()))) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::NOT_FOUND, "unregistered WorldSubSystem: " + subName)));
                    return;
                }

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr> executed;
                const auto st = RunAndPush(ctx.document->MakeSubSystemEnabledCommand(subName, enabled), executed,
                                           ctx.document->GetLastError().empty() ? "failed to update subsystem enabled state"
                                                                                : ctx.document->GetLastError());
                if (!st) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(st));
                    return;
                }
                if (const auto cSt =
                        CommitSingleStepBatch(ctx, "MCP: world_subsystem_set_enabled", executed, true, "sky://world/subsystems");
                    !cSt) {
                    done(McpToolResult::FromError(cSt));
                    return;
                }
                LOG_I(AUDIT_TAG, "tool=world_subsystem_set_enabled name=%s enabled=%d", subName.c_str(), enabled ? 1 : 0);
                rapidjson::Document outDoc(rapidjson::kObjectType);
                auto               &alloc = outDoc.GetAllocator();
                AddStr(outDoc, "name", subName, alloc);
                outDoc.AddMember("enabled", enabled, alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        // Tool: scene_batch_edit (Tier 1)
        {
            McpToolDesc desc;
            desc.name = "scene_batch_edit";
            desc.description =
                "Execute an ordered batch of SceneDocument operations inside one atomic undoable transaction with $ref:<alias> references.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"label":{"type":"string","default":"MCP: scene_batch_edit"},"ops":{"type":"array","minItems":1,"maxItems":512,"items":{"type":"object","properties":{"op":{"type":"string","enum":["actor_create","actor_delete","actor_rename","actor_add_component","actor_remove_component","actor_set_parent","component_set_property"]}},"required":["op"]}}},"required":["ops"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = true;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto st = RequireEditableScene(ctx); !st) {
                    done(McpToolResult::FromError(st));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("ops") || !args["ops"].IsArray()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected array argument 'ops'")));
                    return;
                }
                const auto &ops = args["ops"];
                if (ops.Empty() || ops.Size() > 512) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'ops' must contain between 1 and 512 operations")));
                    return;
                }
                std::string label = "MCP: scene_batch_edit";
                if (args.HasMember("label") && args["label"].IsString() && args["label"].GetStringLength() > 0) {
                    label = args["label"].GetString();
                }

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr>   executed;
                std::unordered_map<std::string, Uuid> aliases;
                rapidjson::Document                   outDoc(rapidjson::kObjectType);
                auto                                 &alloc = outDoc.GetAllocator();
                JsonValue                             resultsArr(rapidjson::kArrayType);

                auto failAt = [&](rapidjson::SizeType idx, std::string_view opName, const McpStatus &err) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(McpStatus::Error(
                        err.code,
                        "batch op #" + std::to_string(idx) + " (" + std::string(opName) + ") failed: " + err.message)));
                };

                for (rapidjson::SizeType idx = 0; idx < ops.Size(); ++idx) {
                    const auto &step = ops[idx];
                    if (!step.IsObject() || !step.HasMember("op") || !step["op"].IsString()) {
                        failAt(idx, "unknown", McpStatus::Error(McpErrorCode::INVALID_REQUEST, "each op must have string 'op'"));
                        return;
                    }
                    const std::string_view opName(step["op"].GetString(), step["op"].GetStringLength());

                    if (opName == "actor_create") {
                        Uuid parentId;
                        if (step.HasMember("parentUuid") && !step["parentUuid"].IsNull()) {
                            if (!step["parentUuid"].IsString()) {
                                failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'parentUuid' must be string or null"));
                                return;
                            }
                            if (step["parentUuid"].GetStringLength() > 0) {
                                const auto pSt = ResolveActorUuidOrRef(step["parentUuid"].GetString(), aliases, parentId);
                                if (!pSt) {
                                    failAt(idx, opName, pSt);
                                    return;
                                }
                            }
                        }
                        Uuid        createdId;
                        std::string actorName;
                        const auto  st = ExecuteActorCreateStep(ctx, step, parentId, executed, createdId, actorName);
                        if (!st) {
                            failAt(idx, opName, st);
                            return;
                        }
                        if (step.HasMember("alias") && step["alias"].IsString() && step["alias"].GetStringLength() > 0) {
                            aliases[step["alias"].GetString()] = createdId;
                        }
                        JsonValue res(rapidjson::kObjectType);
                        AddStr(res, "op", opName, alloc);
                        AddStr(res, "uuid", createdId.ToString(), alloc);
                        AddStr(res, "name", actorName, alloc);
                        resultsArr.PushBack(res, alloc);
                        continue;
                    }

                    if (opName == "actor_delete") {
                        const bool hasActorUuid = step.HasMember("actorUuid") && step["actorUuid"].IsString();
                        const bool hasUuid      = step.HasMember("uuid") && step["uuid"].IsString();
                        if (!hasActorUuid && !hasUuid) {
                            failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "actor_delete requires 'actorUuid' (or 'uuid')"));
                            return;
                        }
                        const std::string idStr = hasActorUuid ? step["actorUuid"].GetString() : step["uuid"].GetString();
                        if (hasActorUuid && hasUuid && idStr != step["uuid"].GetString()) {
                            failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'actorUuid' and 'uuid' must match"));
                            return;
                        }
                        Uuid       targetId;
                        const auto idSt = ResolveActorUuidOrRef(idStr, aliases, targetId);
                        if (!idSt) {
                            failAt(idx, opName, idSt);
                            return;
                        }
                        if (const auto st = ExecuteActorDeleteStep(ctx, targetId, executed); !st) {
                            failAt(idx, opName, st);
                            return;
                        }
                        JsonValue res(rapidjson::kObjectType);
                        AddStr(res, "op", opName, alloc);
                        AddStr(res, "actorUuid", targetId.ToString(), alloc);
                        AddStr(res, "uuid", targetId.ToString(), alloc);
                        resultsArr.PushBack(res, alloc);
                        continue;
                    }

                    if (opName == "actor_rename") {
                        if (!step.HasMember("actorUuid") || !step["actorUuid"].IsString() || !step.HasMember("name") ||
                            !step["name"].IsString()) {
                            failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "requires 'actorUuid' and 'name'"));
                            return;
                        }
                        Uuid       actorId;
                        const auto idSt = ResolveActorUuidOrRef(step["actorUuid"].GetString(), aliases, actorId);
                        if (!idSt) {
                            failAt(idx, opName, idSt);
                            return;
                        }
                        if (const auto st = ExecuteActorRenameStep(ctx, actorId, step["name"].GetString(), executed); !st) {
                            failAt(idx, opName, st);
                            return;
                        }
                        JsonValue res(rapidjson::kObjectType);
                        AddStr(res, "op", opName, alloc);
                        AddStr(res, "actorUuid", actorId.ToString(), alloc);
                        AddStr(res, "name", step["name"].GetString(), alloc);
                        resultsArr.PushBack(res, alloc);
                        continue;
                    }

                    if (opName == "actor_add_component") {
                        if (!step.HasMember("actorUuid") || !step["actorUuid"].IsString() ||
                            !step.HasMember("componentType") || !step["componentType"].IsString()) {
                            failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "requires 'actorUuid' and 'componentType'"));
                            return;
                        }
                        Uuid       actorId;
                        const auto idSt = ResolveActorUuidOrRef(step["actorUuid"].GetString(), aliases, actorId);
                        if (!idSt) {
                            failAt(idx, opName, idSt);
                            return;
                        }
                        if (const auto st = ExecuteActorAddComponentStep(ctx, actorId, step["componentType"].GetString(), executed); !st) {
                            failAt(idx, opName, st);
                            return;
                        }
                        JsonValue res(rapidjson::kObjectType);
                        AddStr(res, "op", opName, alloc);
                        AddStr(res, "actorUuid", actorId.ToString(), alloc);
                        AddStr(res, "componentType", step["componentType"].GetString(), alloc);
                        resultsArr.PushBack(res, alloc);
                        continue;
                    }

                    if (opName == "actor_remove_component") {
                        if (!step.HasMember("actorUuid") || !step["actorUuid"].IsString() ||
                            !step.HasMember("componentType") || !step["componentType"].IsString()) {
                            failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "requires 'actorUuid' and 'componentType'"));
                            return;
                        }
                        Uuid       actorId;
                        const auto idSt = ResolveActorUuidOrRef(step["actorUuid"].GetString(), aliases, actorId);
                        if (!idSt) {
                            failAt(idx, opName, idSt);
                            return;
                        }
                        if (const auto st = ExecuteActorRemoveComponentStep(ctx, actorId, step["componentType"].GetString(), executed); !st) {
                            failAt(idx, opName, st);
                            return;
                        }
                        JsonValue res(rapidjson::kObjectType);
                        AddStr(res, "op", opName, alloc);
                        AddStr(res, "actorUuid", actorId.ToString(), alloc);
                        AddStr(res, "componentType", step["componentType"].GetString(), alloc);
                        resultsArr.PushBack(res, alloc);
                        continue;
                    }

                    if (opName == "actor_set_parent") {
                        if (!step.HasMember("actorUuid") || !step["actorUuid"].IsString()) {
                            failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "requires 'actorUuid'"));
                            return;
                        }
                        Uuid       actorId;
                        const auto idSt = ResolveActorUuidOrRef(step["actorUuid"].GetString(), aliases, actorId);
                        if (!idSt) {
                            failAt(idx, opName, idSt);
                            return;
                        }
                        Uuid parentId;
                        if (step.HasMember("parentUuid") && !step["parentUuid"].IsNull()) {
                            if (!step["parentUuid"].IsString()) {
                                failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'parentUuid' must be string or null"));
                                return;
                            }
                            if (step["parentUuid"].GetStringLength() > 0) {
                                const auto pSt = ResolveActorUuidOrRef(step["parentUuid"].GetString(), aliases, parentId);
                                if (!pSt) {
                                    failAt(idx, opName, pSt);
                                    return;
                                }
                            }
                        }
                        const bool preserveWorld =
                            !step.HasMember("preserveWorldTransform") || !step["preserveWorldTransform"].IsBool() ||
                            step["preserveWorldTransform"].GetBool();
                        if (const auto st = ExecuteActorSetParentStep(ctx, actorId, parentId, preserveWorld, executed); !st) {
                            failAt(idx, opName, st);
                            return;
                        }
                        JsonValue res(rapidjson::kObjectType);
                        AddStr(res, "op", opName, alloc);
                        AddStr(res, "actorUuid", actorId.ToString(), alloc);
                        if (static_cast<bool>(parentId)) {
                            AddStr(res, "parentUuid", parentId.ToString(), alloc);
                        }
                        resultsArr.PushBack(res, alloc);
                        continue;
                    }

                    if (opName == "component_set_property") {
                        if (!step.HasMember("actorUuid") || !step["actorUuid"].IsString() ||
                            !step.HasMember("componentType") || !step["componentType"].IsString() ||
                            !step.HasMember("property") || !step["property"].IsString()) {
                            failAt(idx, opName,
                                   McpStatus::Error(McpErrorCode::INVALID_REQUEST, "requires 'actorUuid', 'componentType', and 'property'"));
                            return;
                        }
                        const bool clearOp = step.HasMember("clearOpinion") && step["clearOpinion"].IsBool() && step["clearOpinion"].GetBool();
                        if (!clearOp && !step.HasMember("value")) {
                            failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "requires 'value' or 'clearOpinion': true"));
                            return;
                        }
                        Uuid       actorId;
                        const auto idSt = ResolveActorUuidOrRef(step["actorUuid"].GetString(), aliases, actorId);
                        if (!idSt) {
                            failAt(idx, opName, idSt);
                            return;
                        }
                        const JsonValue *valPtr = step.HasMember("value") ? &step["value"] : nullptr;
                        if (const auto st = ExecuteComponentPropertyStep(
                                ctx, actorId, step["componentType"].GetString(), step["property"].GetString(), valPtr, clearOp, executed);
                            !st) {
                            failAt(idx, opName, st);
                            return;
                        }
                        JsonValue res(rapidjson::kObjectType);
                        AddStr(res, "op", opName, alloc);
                        AddStr(res, "actorUuid", actorId.ToString(), alloc);
                        AddStr(res, "componentType", step["componentType"].GetString(), alloc);
                        AddStr(res, "property", step["property"].GetString(), alloc);
                        resultsArr.PushBack(res, alloc);
                        continue;
                    }

                    failAt(idx, opName, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unsupported batch op: " + std::string(opName)));
                    return;
                }

                if (const auto cSt = CommitSingleStepBatch(ctx, label, executed, true, "sky://world/hierarchy"); !cSt) {
                    done(McpToolResult::FromError(cSt));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=scene_batch_edit label=%s ops=%u", label.c_str(), static_cast<uint32_t>(ops.Size()));

                JsonValue aliasObj(rapidjson::kObjectType);
                for (const auto &kv : aliases) {
                    JsonValue k;
                    k.SetString(kv.first.data(), static_cast<rapidjson::SizeType>(kv.first.size()), alloc);
                    const std::string vStr = kv.second.ToString();
                    JsonValue         v;
                    v.SetString(vStr.data(), static_cast<rapidjson::SizeType>(vStr.size()), alloc);
                    aliasObj.AddMember(k, v, alloc);
                }
                outDoc.AddMember("applied", static_cast<uint64_t>(ops.Size()), alloc);
                outDoc.AddMember("aliases", aliasObj, alloc);
                outDoc.AddMember("results", resultsArr, alloc);
                done(McpToolResult::OkJson(ToJson(outDoc)));
            }) && ok;
        }

        return ok;
    }

} // namespace sky::mcp::detail
