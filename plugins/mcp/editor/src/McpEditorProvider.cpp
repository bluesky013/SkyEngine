//
// Created on 2026/12/15.
//

#include <mcp_editor/McpEditorProvider.h>

#include "McpEditorHelpers.h"
#include "McpJsonReflection.h"

#include <core/logger/Logger.h>
#include <core/math/MathUtil.h>
#include <core/util/Uuid.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/AssetCookService.h>
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/command/CommandService.h>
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
#include <framework/world/Actor.h>
#include <framework/world/World.h>
#include <mcp/McpRegistry.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

static const char *AUDIT_TAG = "McpAudit";

namespace sky::mcp {
namespace {

    using detail::AddStr;
    using detail::BeginHostSceneEdit;
    using detail::ContainsCaseInsensitive;
    using detail::EditableSceneContext;
    using detail::EndHostSceneEdit;
    using detail::FindComponentByTypeName;
    using detail::IsPieActive;
    using detail::JsonAlloc;
    using detail::JsonValue;
    using detail::McpPreExecutedBatchCommand;
    using detail::NotifyAfterEdit;
    using detail::ParseObjectArgs;
    using detail::ReadComponentPropertyJson;
    using detail::RequireEditableScene;
    using detail::RequireReadableScene;
    using detail::RollbackExecutedCommands;
    using detail::SerializeActorDetail;
    using detail::SerializeActorSummary;
    using detail::ToJson;
    using detail::ToLowerCopy;

    std::string_view ResolveSceneMode(const editor::SceneDocument *doc, const World *world)
    {
        if (doc != nullptr) {
            return (doc->AllowsDirectWorldEditing() && !doc->SupportsStructureCommands()) ? "DirectWorld" : "SceneDocument";
        }
        return world != nullptr ? "DirectWorld" : "None";
    }

    bool IsSceneEditable(const editor::EditorHostServices &services,
                         const editor::SceneDocument      *doc,
                         const editor::EditorWorldContext *worldCtx,
                         const World                      *world)
    {
        if (IsPieActive(services) || world == nullptr) {
            return false;
        }
        if (doc != nullptr) {
            return !doc->IsReadOnly();
        }
        return worldCtx != nullptr && worldCtx->IsEditable();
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

    void NotifySceneSwitched()
    {
        if (auto *r = McpRegistry::Get(); r != nullptr) {
            r->NotifyResourceUpdated("sky://editor/state");
            r->NotifyResourceUpdated("sky://world/hierarchy");
            r->NotifyResourceUpdated("sky://scene/layers");
        }
    }

    void HandleWorldLifecycleTool(const McpToolInvocation &inv,
                                  McpContinuation          done,
                                  const char              *toolName,
                                  const char              *actionVerb,
                                  const char              *resultField,
                                  const std::function<bool(std::string_view, std::string &)> &callback,
                                  const editor::EditorHostServices                           &services)
    {
        if (detail::IsPieActive(services)) {
            done(McpToolResult::FromError(McpStatus::Error(
                McpErrorCode::CONFLICT_STATE, std::string("cannot ") + actionVerb + " scenes while Play-In-Editor is active")));
            return;
        }
        if (!callback) {
            done(McpToolResult::FromError(McpStatus::Error(
                McpErrorCode::UNSUPPORTED, std::string("world ") + actionVerb + " callback is not bound by host")));
            return;
        }
        rapidjson::Document args;
        if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("path") || !args["path"].IsString() ||
            args["path"].GetStringLength() == 0) {
            done(McpToolResult::FromError(
                McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected non-empty string argument 'path'")));
            return;
        }
        const std::string reqPath = args["path"].GetString();
        std::string       err;
        if (!callback(reqPath, err)) {
            done(McpToolResult::FromError(McpStatus::Error(
                McpErrorCode::INVALID_REQUEST, err.empty() ? std::string("failed to ") + actionVerb + " scene" : err)));
            return;
        }
        LOG_I(AUDIT_TAG, "tool=%s path=%s", toolName, reqPath.c_str());
        NotifySceneSwitched();
        rapidjson::Document doc(rapidjson::kObjectType);
        auto               &alloc = doc.GetAllocator();
        doc.AddMember(rapidjson::StringRef(resultField), true, alloc);
        AddStr(doc, "path", reqPath, alloc);
        if (auto *sceneDoc = services.getSceneDocument ? services.getSceneDocument() : nullptr; sceneDoc != nullptr) {
            AddStr(doc, "activeEditLayer", sceneDoc->GetActiveEditLayer(), alloc);
        }
        done(McpToolResult::OkJson(ToJson(doc)));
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

} // namespace

    McpEditorProvider::McpEditorProvider()
        : captureState(std::make_shared<CaptureRegistry>()),
          cookState(std::make_shared<CookRegistry>()),
          playStepState(std::make_shared<PlayStepRegistry>())
    {
    }

    McpEditorProvider::~McpEditorProvider()
    {
        CancelPendingCaptures();
        CancelPendingCooks();
        CancelPendingPlaySteps();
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

    void McpEditorProvider::CancelPendingCooks()
    {
        if (cookState == nullptr) {
            return;
        }
        std::vector<std::shared_ptr<PendingCook>> snapshot;
        {
            std::lock_guard<std::mutex> lock(cookState->mutex);
            snapshot.reserve(cookState->pending.size());
            for (const auto &kv : cookState->pending) {
                snapshot.push_back(kv.second);
            }
            cookState->pending.clear();
        }
        auto      *catalog   = editor::EditorAssetCatalog::Get();
        const auto cancelled = McpStatus::Error(McpErrorCode::CANCELLED, "asset cook wait cancelled on teardown");
        for (const auto &entry : snapshot) {
            if (catalog != nullptr && entry->observerId != 0) {
                catalog->RemoveObserver(entry->observerId);
            }
            if (!entry->completed.exchange(true, std::memory_order_acq_rel) && entry->done) {
                entry->done(McpToolResult::FromError(cancelled));
            }
        }
    }

    void McpEditorProvider::CancelPendingPlaySteps()
    {
        if (playStepState == nullptr) {
            return;
        }
        std::vector<std::shared_ptr<PendingPlayStep>> snapshot;
        {
            std::lock_guard<std::mutex> lock(playStepState->mutex);
            snapshot.reserve(playStepState->pending.size());
            for (const auto &kv : playStepState->pending) {
                snapshot.push_back(kv.second);
            }
            playStepState->pending.clear();
        }
        const auto cancelled = McpStatus::Error(McpErrorCode::CANCELLED, "PIE step cancelled on teardown");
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
                EditableSceneContext ctx;
                const auto           status = RequireReadableScene(ctx);
                if (!status) {
                    return McpResourceResult::FromError(req.uri, status);
                }
                const auto         *worldCtx = editor::EditorWorldContext::Get();
                World              *world    = ctx.CurrentWorld();
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("editable", IsSceneEditable(ctx.services, ctx.document, worldCtx, world), alloc);
                AddStr(doc, "sceneMode", ResolveSceneMode(ctx.document, world), alloc);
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
                EditableSceneContext ctx;
                const auto           status = RequireReadableScene(ctx);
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
                auto *actor = ctx.CurrentWorld()->GetActorByUuid(id);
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
            desc.description  = "Active editor SceneDocument/world editability, active edit layer, Play-In-Editor state, undo/redo counts, and viewports.";
            desc.mimeType     = "application/json";
            desc.requiredTier = McpPermissionTier::READ_ONLY;

            ok = reg.RegisterResource(owner, std::move(desc), [](const McpResourceReadRequest &req) {
                const auto          services = editor::EditorHostServiceRegistry::Get()->GetServices();
                auto               *sceneDoc = services.getSceneDocument ? services.getSceneDocument() : nullptr;
                const auto         *worldCtx = editor::EditorWorldContext::Get();
                World              *world    = (sceneDoc != nullptr && sceneDoc->GetWorld() != nullptr)
                                                   ? sceneDoc->GetWorld()
                                                   : (worldCtx != nullptr ? worldCtx->GetWorld() : nullptr);
                const auto         &cmdSvc   = editor::EditorCore::GetCommandService();
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();

                doc.AddMember("hasWorld", world != nullptr, alloc);
                doc.AddMember("hasSceneDocument", sceneDoc != nullptr, alloc);
                AddStr(doc, "sceneMode", ResolveSceneMode(sceneDoc, world), alloc);
                doc.AddMember("editable", IsSceneEditable(services, sceneDoc, worldCtx, world), alloc);
                doc.AddMember("dirty", sceneDoc != nullptr && sceneDoc->IsDirty(), alloc);
                if (sceneDoc != nullptr) {
                    AddStr(doc, "activeEditLayer", sceneDoc->GetActiveEditLayer(), alloc);
                    if (sceneDoc->IsReadOnly()) {
                        AddStr(doc, "readOnlyReason", sceneDoc->GetReadOnlyReason(), alloc);
                    }
                }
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
                EditableSceneContext ctx;
                const auto           status = RequireReadableScene(ctx);
                if (!status) {
                    done(McpToolResult::FromError(status));
                    return;
                }
                World              *world = ctx.CurrentWorld();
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
            desc.description = "Create an actor through SceneDocument (or direct world) inside an undoable CommandService transaction.";
            desc.inputSchemaJson =
                R"json({"type":"object","properties":{"name":{"type":"string","default":"Actor"},"creatorId":{"type":"string","default":""},"parentUuid":{"type":["string","null"],"default":""},"translation":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"rotationEuler":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Euler rotation in degrees (YZX order)"},"scale":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"components":{"type":"array","items":{"type":"string"}}}})json";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto sStatus = RequireEditableScene(ctx); !sStatus) {
                    done(McpToolResult::FromError(sStatus));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }

                Uuid parentUuid;
                if (args.HasMember("parentUuid") && !args["parentUuid"].IsNull()) {
                    if (!args["parentUuid"].IsString()) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'parentUuid' must be a string or null")));
                        return;
                    }
                    if (args["parentUuid"].GetStringLength() > 0) {
                        parentUuid = Uuid::CreateFromString(args["parentUuid"].GetString());
                        if (!static_cast<bool>(parentUuid)) {
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid parentUuid format")));
                            return;
                        }
                    }
                }

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr> executed;
                Uuid                                createdId;
                std::string                         actorName;
                const auto                          stepSt =
                    detail::ExecuteActorCreateStep(ctx, args, parentUuid, executed, createdId, actorName);
                if (!stepSt) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(stepSt));
                    return;
                }

                auto      &cmdSvc   = editor::EditorCore::GetCommandService();
                const bool recorded = cmdSvc.Execute(
                    std::make_unique<McpPreExecutedBatchCommand>("MCP: actor_create", std::move(executed)));
                if (!recorded) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to record actor_create in CommandService")));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=actor_create uuid=%s name=%s", createdId.ToString().c_str(), actorName.c_str());
                EndHostSceneEdit(ctx, true, "sky://world/hierarchy");

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                if (const auto *created = ctx.CurrentWorld()->GetActorByUuid(createdId); created != nullptr) {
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
            desc.description = "Delete an actor (or subtree) through SceneDocument (or direct world) inside an undoable CommandService transaction.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string","description":"Actor UUID to delete"},"uuid":{"type":"string","description":"Backward-compatible alias for actorUuid"}}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = true;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto sStatus = RequireEditableScene(ctx); !sStatus) {
                    done(McpToolResult::FromError(sStatus));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args)) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid JSON arguments")));
                    return;
                }
                const bool hasActorUuid = args.HasMember("actorUuid") && args["actorUuid"].IsString();
                const bool hasUuid      = args.HasMember("uuid") && args["uuid"].IsString();
                if (!hasActorUuid && !hasUuid) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string argument 'actorUuid' (or 'uuid')")));
                    return;
                }
                const std::string idStr = hasActorUuid ? args["actorUuid"].GetString() : args["uuid"].GetString();
                if (hasActorUuid && hasUuid && idStr != args["uuid"].GetString()) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'actorUuid' and 'uuid' must match when both are provided")));
                    return;
                }
                const Uuid id = Uuid::CreateFromString(idStr);
                if (!static_cast<bool>(id)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actor uuid")));
                    return;
                }

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr> executed;
                const auto                          stepSt = detail::ExecuteActorDeleteStep(ctx, id, executed);
                if (!stepSt) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(stepSt));
                    return;
                }

                auto      &cmdSvc   = editor::EditorCore::GetCommandService();
                const bool recorded = cmdSvc.Execute(
                    std::make_unique<McpPreExecutedBatchCommand>("MCP: actor_delete", std::move(executed)));
                if (!recorded) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to record actor_delete in CommandService")));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=actor_delete uuid=%s", id.ToString().c_str());
                EndHostSceneEdit(ctx, true, "sky://world/hierarchy");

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
                EditableSceneContext ctx;
                const auto           status = RequireReadableScene(ctx);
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
                const Uuid id    = Uuid::CreateFromString(args["actorUuid"].GetString());
                auto      *actor = static_cast<bool>(id) ? ctx.CurrentWorld()->GetActorByUuid(id) : nullptr;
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
            desc.description = "Write a reflected component property (or clear an authored USD layer opinion with clearOpinion: true) inside an undoable transaction.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"actorUuid":{"type":"string"},"componentType":{"type":"string"},"property":{"type":"string"},"value":{},"clearOpinion":{"type":"boolean","default":false}},"required":["actorUuid","componentType","property"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto sStatus = RequireEditableScene(ctx); !sStatus) {
                    done(McpToolResult::FromError(sStatus));
                    return;
                }
                rapidjson::Document args;
                if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") ||
                    !args["actorUuid"].IsString() || !args.HasMember("componentType") ||
                    !args["componentType"].IsString() || !args.HasMember("property") ||
                    !args["property"].IsString()) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST,
                        "expected 'actorUuid', 'componentType', and 'property'")));
                    return;
                }
                const bool clearOpinion =
                    args.HasMember("clearOpinion") && args["clearOpinion"].IsBool() && args["clearOpinion"].GetBool();
                if (!clearOpinion && !args.HasMember("value")) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INVALID_REQUEST, "expected 'value' or 'clearOpinion': true")));
                    return;
                }

                const Uuid id = Uuid::CreateFromString(args["actorUuid"].GetString());
                if (!static_cast<bool>(id)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actorUuid")));
                    return;
                }
                const std::string compTypeName = args["componentType"].GetString();
                const std::string propPath     = args["property"].GetString();
                const JsonValue  *valPtr       = args.HasMember("value") ? &args["value"] : nullptr;

                BeginHostSceneEdit(ctx);
                std::vector<editor::UndoCommandPtr> executed;
                const auto                          stepSt =
                    detail::ExecuteComponentPropertyStep(ctx, id, compTypeName, propPath, valPtr, clearOpinion, executed);
                if (!stepSt) {
                    RollbackExecutedCommands(executed);
                    done(McpToolResult::FromError(stepSt));
                    return;
                }

                auto      &cmdSvc   = editor::EditorCore::GetCommandService();
                const bool recorded = cmdSvc.Execute(
                    std::make_unique<McpPreExecutedBatchCommand>("MCP: component_set_property", std::move(executed)));
                if (!recorded) {
                    done(McpToolResult::FromError(McpStatus::Error(
                        McpErrorCode::INTERNAL_ERROR, "failed to record component_set_property in CommandService")));
                    return;
                }

                LOG_I(AUDIT_TAG, "tool=component_set_property actor=%s component=%s property=%s clearOpinion=%d",
                      id.ToString().c_str(), compTypeName.c_str(), propPath.c_str(), clearOpinion ? 1 : 0);
                EndHostSceneEdit(ctx, false, "sky://world/actor/" + id.ToString());

                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("ok", true, alloc);
                if (clearOpinion) {
                    doc.AddMember("clearedOpinion", true, alloc);
                }
                if (auto *updatedActor = ctx.CurrentWorld()->GetActorByUuid(id); updatedActor != nullptr) {
                    if (auto *updatedComp = FindComponentByTypeName(*updatedActor, compTypeName); updatedComp != nullptr) {
                        JsonValue updatedVal;
                        if (ReadComponentPropertyJson(*updatedComp, propPath, updatedVal, alloc)) {
                            doc.AddMember("value", updatedVal, alloc);
                        }
                    }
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
                EditableSceneContext ctx;
                if (const auto sStatus = RequireEditableScene(ctx); !sStatus) {
                    done(McpToolResult::FromError(sStatus));
                    return;
                }
                BeginHostSceneEdit(ctx);
                auto      &cmdSvc = editor::EditorCore::GetCommandService();
                const bool undone = cmdSvc.Undo();
                if (undone) {
                    LOG_I(AUDIT_TAG, "tool=editor_undo remainingUndo=%u", cmdSvc.GetUndoCount());
                    EndHostSceneEdit(ctx, true, "sky://world/hierarchy");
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
                EditableSceneContext ctx;
                if (const auto sStatus = RequireEditableScene(ctx); !sStatus) {
                    done(McpToolResult::FromError(sStatus));
                    return;
                }
                BeginHostSceneEdit(ctx);
                auto      &cmdSvc = editor::EditorCore::GetCommandService();
                const bool redone = cmdSvc.Redo();
                if (redone) {
                    LOG_I(AUDIT_TAG, "tool=editor_redo remainingRedo=%u", cmdSvc.GetRedoCount());
                    EndHostSceneEdit(ctx, true, "sky://world/hierarchy");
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
            desc.description     = "Save the active SceneDocument edit layer / edit world via the host DocumentService.";
            desc.inputSchemaJson = R"({"type":"object","properties":{}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &, McpContinuation done) {
                EditableSceneContext ctx;
                if (const auto sStatus = RequireEditableScene(ctx); !sStatus) {
                    done(McpToolResult::FromError(sStatus));
                    return;
                }
                BeginHostSceneEdit(ctx);
                std::string err;
                bool        saved = false;
                if (ctx.services.saveWorld) {
                    saved = ctx.services.saveWorld(err);
                } else if (ctx.document != nullptr) {
                    saved = ctx.document->SaveActiveLayer();
                    if (!saved) {
                        err = ctx.document->GetLastError();
                    }
                } else {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::UNSUPPORTED, "world save callback is not bound by host")));
                    return;
                }
                if (!saved) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, err.empty() ? "world save failed" : err)));
                    return;
                }
                LOG_I(AUDIT_TAG, "tool=world_save ok=true");
                EndHostSceneEdit(ctx, false, "sky://scene/layers");
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                doc.AddMember("saved", true, alloc);
                if (ctx.document != nullptr) {
                    AddStr(doc, "activeEditLayer", ctx.document->GetActiveEditLayer(), alloc);
                }
                done(McpToolResult::OkJson(ToJson(doc)));
            }) && ok;
        }

        // Tool: world_open (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "world_open";
            desc.description = "Open an existing scene document inside the active project's assets directory (e.g. scenes/street.usda).";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"path":{"type":"string","description":"Project-relative scene path under assets/, e.g. scenes/street.usda or Project/scenes/street.usda"}},"required":["path"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                HandleWorldLifecycleTool(inv, std::move(done), "world_open", "open", "opened", services.openWorld, services);
            }) && ok;
        }

        // Tool: world_create (Tier 1)
        {
            McpToolDesc desc;
            desc.name        = "world_create";
            desc.description = "Create and activate a new empty scene document inside the active project's assets directory (does not overwrite existing files).";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"path":{"type":"string","description":"Destination scene path under assets/, e.g. scenes/street_seed42.usda or Project/scenes/street_seed42.usda"}},"required":["path"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;

            ok = reg.RegisterTool(owner, std::move(desc), [](const McpToolInvocation &inv, McpContinuation done) {
                const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
                HandleWorldLifecycleTool(inv, std::move(done), "world_create", "create", "created", services.createWorld, services);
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

                const auto items = catalog->Gather(typeFilter);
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

        // Tool: asset_cook (Tier 1 for single-asset uuid/wait; Tier 2 for full-project all:true)
        {
            McpToolDesc desc;
            desc.name        = "asset_cook";
            desc.description = "Enqueue a single-asset cook (Tier 1 EDITOR_SAFE, supports async wait:true) or full-project cook-all (Tier 2 ASSET_AND_CONSOLE).";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"uuid":{"type":"string","default":""},"all":{"type":"boolean","default":false},"wait":{"type":"boolean","default":false}}})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = true;
            desc.isAsync         = true;

            ok = reg.RegisterTool(owner, std::move(desc), [cookWeak = std::weak_ptr<CookRegistry>(cookState)](const McpToolInvocation &inv, McpContinuation done) {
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
                const bool wait    = args.HasMember("wait") && args["wait"].IsBool() && args["wait"].GetBool();
                rapidjson::Document doc(rapidjson::kObjectType);
                auto               &alloc = doc.GetAllocator();
                if (cookAll) {
                    if (static_cast<uint8_t>(inv.activeTier) < static_cast<uint8_t>(McpPermissionTier::ASSET_AND_CONSOLE)) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::FORBIDDEN_TIER,
                            "asset_cook with 'all': true requires tier ASSET_AND_CONSOLE")));
                        return;
                    }
                    if (wait) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'wait': true is only supported for single-asset 'uuid' cook")));
                        return;
                    }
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

                if (!wait) {
                    cookSvc->RequestCook(id);
                    LOG_I(AUDIT_TAG, "tool=asset_cook uuid=%s wait=false", id.ToString().c_str());
                    doc.AddMember("queued", true, alloc);
                    AddStr(doc, "uuid", id.ToString(), alloc);
                    if (const auto *catalog = editor::EditorAssetCatalog::Get(); catalog != nullptr) {
                        AddStr(doc, "cookState", CookStateToString(catalog->GetCookState(id)), alloc);
                    }
                    done(McpToolResult::OkJson(ToJson(doc)));
                    return;
                }

                const auto state = cookWeak.lock();
                if (state == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::CANCELLED, "editor MCP provider is shutting down")));
                    return;
                }
                auto *catalog = editor::EditorAssetCatalog::Get();
                if (catalog == nullptr) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "EditorAssetCatalog unavailable for cook wait")));
                    return;
                }

                // Reject unknown UUIDs up front so wait:true cannot hang indefinitely on unregistered assets.
                const auto initialCookState = catalog->GetCookState(id);
                editor::EditorAssetItem existingItem;
                const bool knownInCatalog = catalog->Find(id, existingItem);
                const bool knownInDb      = AssetDataBase::Get() != nullptr && AssetDataBase::Get()->FindAsset(id) != nullptr;
                if (initialCookState != editor::AssetCookState::Cooking && !knownInCatalog && !knownInDb) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::NOT_FOUND, "asset uuid not found for cook wait: " + id.ToString())));
                    return;
                }

                auto entry                = std::make_shared<PendingCook>();
                entry->token              = state->nextToken.fetch_add(1, std::memory_order_acq_rel);
                entry->startStateRevision = catalog->GetStateRevision();
                entry->assetUuid          = id;
                entry->done               = std::move(done);

                auto tryResolve = [cookWeak, entry]() {
                    auto *cat = editor::EditorAssetCatalog::Get();
                    if (cat == nullptr) {
                        return;
                    }
                    // Wait until state revision advances past submission so stale Ready/Failed states are never returned.
                    if (cat->GetStateRevision() <= entry->startStateRevision) {
                        return;
                    }
                    const auto cookStatus = cat->GetCookState(entry->assetUuid);
                    if (cookStatus != editor::AssetCookState::Ready && cookStatus != editor::AssetCookState::Failed) {
                        return;
                    }
                    if (entry->completed.exchange(true, std::memory_order_acq_rel)) {
                        return;
                    }
                    if (entry->observerId != 0) {
                        cat->RemoveObserver(entry->observerId);
                    }
                    if (const auto locked = cookWeak.lock(); locked != nullptr) {
                        std::lock_guard<std::mutex> lock(locked->mutex);
                        locked->pending.erase(entry->token);
                    }
                    rapidjson::Document resDoc(rapidjson::kObjectType);
                    auto               &rAlloc = resDoc.GetAllocator();
                    resDoc.AddMember("queued", true, rAlloc);
                    resDoc.AddMember("waited", true, rAlloc);
                    AddStr(resDoc, "uuid", entry->assetUuid.ToString(), rAlloc);
                    AddStr(resDoc, "cookState", CookStateToString(cookStatus), rAlloc);
                    std::string errMsg;
                    if (cookStatus == editor::AssetCookState::Failed && cat->GetCookError(entry->assetUuid, errMsg) && !errMsg.empty()) {
                        AddStr(resDoc, "cookError", errMsg, rAlloc);
                    }
                    entry->done(McpToolResult::OkJson(ToJson(resDoc)));
                };

                // Register observer before RequestCook so synchronous or immediate completions are never missed.
                entry->observerId = catalog->AddObserver(tryResolve);
                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    state->pending.emplace(entry->token, entry);
                }

                cookSvc->RequestCook(id);
                LOG_I(AUDIT_TAG, "tool=asset_cook uuid=%s wait=true", id.ToString().c_str());
                tryResolve();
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

        // Tool: pie_control (Tier 1; async when stepping with host frame-paced stepPlaySession)
        {
            McpToolDesc desc;
            desc.name        = "pie_control";
            desc.description = "Control Play-In-Editor session state (play, pause, stop, step, status). 'step' advances deterministically by 'seconds' and pauses for viewport inspection.";
            desc.inputSchemaJson =
                R"({"type":"object","properties":{"action":{"type":"string","enum":["play","pause","stop","step","status"]},"seconds":{"type":"number","minimum":0.004,"maximum":10.0,"default":1.0},"fixedDt":{"type":"number","minimum":0.0041667,"maximum":0.25,"default":0.0166667}},"required":["action"]})";
            desc.requiredTier    = McpPermissionTier::EDITOR_SAFE;
            desc.readOnlyHint    = false;
            desc.destructiveHint = false;
            desc.idempotentHint  = false;
            desc.isAsync         = true;

            ok = reg.RegisterTool(owner, std::move(desc), [stepWeak = std::weak_ptr<PlayStepRegistry>(playStepState)](const McpToolInvocation &inv, McpContinuation done) {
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
                if (action == "step") {
                    float seconds = 1.0f;
                    float fixedDt = 1.0f / 60.0f;
                    if (args.HasMember("seconds")) {
                        if (!args["seconds"].IsNumber() || !std::isfinite(args["seconds"].GetDouble())) {
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'seconds' must be a finite number")));
                            return;
                        }
                        seconds = static_cast<float>(args["seconds"].GetDouble());
                    }
                    if (args.HasMember("fixedDt")) {
                        if (!args["fixedDt"].IsNumber() || !std::isfinite(args["fixedDt"].GetDouble())) {
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'fixedDt' must be a finite number")));
                            return;
                        }
                        fixedDt = static_cast<float>(args["fixedDt"].GetDouble());
                    }
                    if (seconds <= 0.0f || seconds > editor::PlaySession::kMaxStepSeconds ||
                        fixedDt < editor::PlaySession::kMinStepFixedDt || fixedDt > editor::PlaySession::kMaxStepFixedDt ||
                        seconds > fixedDt * static_cast<float>(editor::PlaySession::kMaxStepIterations) + 1e-4f) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INVALID_REQUEST,
                            "'seconds' must be in (0, 10], 'fixedDt' in [1/240, 0.25], and total steps <= 600")));
                        return;
                    }
                    auto makeStepReply = [](editor::PlaySession *session) {
                        LOG_I(AUDIT_TAG, "tool=pie_control action=step state=%.*s time=%.3f",
                              static_cast<int>(PlayStateToString(session->GetState()).size()),
                              PlayStateToString(session->GetState()).data(),
                              static_cast<double>(session->GetTime()));
                        if (auto *r = McpRegistry::Get(); r != nullptr) {
                            r->NotifyResourceUpdated("sky://editor/state");
                        }
                        rapidjson::Document doc(rapidjson::kObjectType);
                        auto               &alloc = doc.GetAllocator();
                        AddStr(doc, "state", PlayStateToString(session->GetState()), alloc);
                        doc.AddMember("time", static_cast<double>(session->GetTime()), alloc);
                        return McpToolResult::OkJson(ToJson(doc));
                    };
                    if (services.stepPlaySession) {
                        const auto state = stepWeak.lock();
                        if (state == nullptr) {
                            done(McpToolResult::FromError(
                                McpStatus::Error(McpErrorCode::CANCELLED, "editor MCP provider is shutting down")));
                            return;
                        }
                        auto entry   = std::make_shared<PendingPlayStep>();
                        entry->token = state->nextToken.fetch_add(1, std::memory_order_acq_rel);
                        entry->done  = std::move(done);
                        {
                            std::lock_guard<std::mutex> lock(state->mutex);
                            state->pending.emplace(entry->token, entry);
                        }
                        auto *sessionPtr = services.playSession;
                        auto  onStepDone = [stepWeak, entry, sessionPtr, makeStepReply](bool stepOk, std::string err) {
                            if (entry->completed.exchange(true, std::memory_order_acq_rel)) {
                                return;
                            }
                            if (const auto locked = stepWeak.lock(); locked != nullptr) {
                                std::lock_guard<std::mutex> lock(locked->mutex);
                                locked->pending.erase(entry->token);
                            }
                            if (!stepOk) {
                                entry->done(McpToolResult::FromError(McpStatus::Error(
                                    McpErrorCode::CONFLICT_STATE, err.empty() ? "PIE step failed" : err)));
                                return;
                            }
                            entry->done(makeStepReply(sessionPtr));
                        };
                        if (!services.stepPlaySession(seconds, fixedDt, std::move(onStepDone))) {
                            if (!entry->completed.exchange(true, std::memory_order_acq_rel)) {
                                {
                                    std::lock_guard<std::mutex> lock(state->mutex);
                                    state->pending.erase(entry->token);
                                }
                                entry->done(McpToolResult::FromError(McpStatus::Error(
                                    McpErrorCode::CONFLICT_STATE, "PIE step rejected (another step in progress or no world)")));
                            }
                        }
                        return;
                    }
                    if (!services.playSession->Step(seconds, fixedDt)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::CONFLICT_STATE, "PIE transition rejected: step")));
                        return;
                    }
                    done(makeStepReply(services.playSession));
                    return;
                }

                bool actionOk = true;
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
            desc.description = "Update EditorCamera position, pivot, orientation (radians), FOV (radians or degrees), or focus point for a viewport.";
            desc.inputSchemaJson =
                R"json({"type":"object","properties":{"viewportId":{"type":"string","default":"viewport"},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"focusTarget":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3},"yaw":{"type":"number","description":"Camera yaw in radians"},"pitch":{"type":"number","description":"Camera pitch in radians, clamped to (-pi/2, pi/2)"},"orbitDistance":{"type":"number","description":"Positive orbit distance from focusTarget"},"verticalFov":{"type":"number","description":"Vertical FOV in radians, must be in (0, pi)"},"verticalFovDeg":{"type":"number","description":"Vertical FOV in degrees, must be in (0, 180)"}}})json";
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

                bool    hasPosition      = false;
                bool    hasFocusTarget   = false;
                bool    hasYaw           = false;
                bool    hasPitch         = false;
                bool    hasOrbitDistance = false;
                bool    hasVerticalFov   = false;
                Vector3 reqPosition      = camera->position;
                Vector3 reqFocusTarget   = camera->pivot;
                float   reqYaw           = camera->yaw;
                float   reqPitch         = camera->pitch;
                float   reqOrbitDistance = camera->orbitDistance;
                float   reqVerticalFov   = camera->verticalFov;

                auto ParseFiniteVec3 = [](const JsonValue &val, Vector3 &out) -> bool {
                    if (!val.IsArray() || val.Size() != 3 || !val[0].IsNumber() || !val[1].IsNumber() || !val[2].IsNumber()) {
                        return false;
                    }
                    const float x = static_cast<float>(val[0].GetDouble());
                    const float y = static_cast<float>(val[1].GetDouble());
                    const float z = static_cast<float>(val[2].GetDouble());
                    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
                        return false;
                    }
                    out = Vector3(x, y, z);
                    return true;
                };

                if (args.HasMember("position")) {
                    if (!ParseFiniteVec3(args["position"], reqPosition)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'position' must be a finite 3-number array")));
                        return;
                    }
                    hasPosition = true;
                }
                if (args.HasMember("focusTarget")) {
                    if (!ParseFiniteVec3(args["focusTarget"], reqFocusTarget)) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'focusTarget' must be a finite 3-number array")));
                        return;
                    }
                    hasFocusTarget = true;
                }
                if (args.HasMember("yaw")) {
                    if (!args["yaw"].IsNumber() || !std::isfinite(args["yaw"].GetDouble())) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'yaw' must be a finite number (radians)")));
                        return;
                    }
                    reqYaw = static_cast<float>(args["yaw"].GetDouble());
                    hasYaw = true;
                }
                if (args.HasMember("pitch")) {
                    if (!args["pitch"].IsNumber() || !std::isfinite(args["pitch"].GetDouble())) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'pitch' must be a finite number (radians)")));
                        return;
                    }
                    reqPitch = static_cast<float>(args["pitch"].GetDouble());
                    hasPitch = true;
                }
                if (args.HasMember("orbitDistance")) {
                    if (!args["orbitDistance"].IsNumber() || !std::isfinite(args["orbitDistance"].GetDouble()) ||
                        args["orbitDistance"].GetDouble() <= 0.0) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'orbitDistance' must be a positive finite number")));
                        return;
                    }
                    reqOrbitDistance = static_cast<float>(args["orbitDistance"].GetDouble());
                    hasOrbitDistance = true;
                }
                if (args.HasMember("verticalFov") && args.HasMember("verticalFovDeg")) {
                    done(McpToolResult::FromError(
                        McpStatus::Error(McpErrorCode::INVALID_REQUEST, "specify either 'verticalFov' (radians) or 'verticalFovDeg' (degrees), not both")));
                    return;
                }
                if (args.HasMember("verticalFov")) {
                    if (!args["verticalFov"].IsNumber() || !std::isfinite(args["verticalFov"].GetDouble())) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'verticalFov' must be a finite number in radians")));
                        return;
                    }
                    const double fov = args["verticalFov"].GetDouble();
                    if (fov <= 0.0 || fov >= static_cast<double>(PI)) {
                        done(McpToolResult::FromError(McpStatus::Error(
                            McpErrorCode::INVALID_REQUEST,
                            "'verticalFov' must be in radians within (0, pi); use 'verticalFovDeg' for degrees")));
                        return;
                    }
                    reqVerticalFov = static_cast<float>(fov);
                    hasVerticalFov = true;
                }
                if (args.HasMember("verticalFovDeg")) {
                    if (!args["verticalFovDeg"].IsNumber() || !std::isfinite(args["verticalFovDeg"].GetDouble())) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'verticalFovDeg' must be a finite number in degrees")));
                        return;
                    }
                    const double deg = args["verticalFovDeg"].GetDouble();
                    if (deg <= 0.0 || deg >= 180.0) {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'verticalFovDeg' must be within (0, 180) degrees")));
                        return;
                    }
                    reqVerticalFov = static_cast<float>(deg * (static_cast<double>(PI) / 180.0));
                    hasVerticalFov = true;
                }

                if (hasPosition && hasFocusTarget && !hasYaw && !hasPitch) {
                    camera->LookAt(reqPosition, reqFocusTarget);
                    if (hasOrbitDistance) {
                        camera->orbitDistance = reqOrbitDistance;
                        camera->Focus(reqFocusTarget);
                    }
                } else {
                    if (hasPosition) {
                        camera->position = reqPosition;
                    }
                    if (hasYaw) {
                        camera->yaw = reqYaw;
                    }
                    if (hasPitch) {
                        camera->SetPitch(reqPitch);
                    }
                    if (hasOrbitDistance) {
                        camera->orbitDistance = reqOrbitDistance;
                    }
                    if (hasFocusTarget) {
                        camera->Focus(reqFocusTarget);
                    }
                }
                if (hasVerticalFov) {
                    camera->verticalFov = reqVerticalFov;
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
                doc.AddMember("verticalFov", static_cast<double>(camera->verticalFov), alloc);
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

        ok = detail::RegisterSceneAuthoringTools(reg, owner) && ok;

        return ok;
    }

    void McpEditorProvider::Unregister(McpRegistry &reg)
    {
        CancelPendingCaptures();
        CancelPendingCooks();
        CancelPendingPlaySteps();
        reg.UnregisterByOwner(GetProviderId());
    }

} // namespace sky::mcp
