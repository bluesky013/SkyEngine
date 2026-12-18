#include <animation/editor/AnimationMcpProvider.h>

#include "AnimationMcpHelpers.h"

#include <animation/IAnimationInstanceControl.h>
#include <animation/IAnimationPoseQuery.h>
#include <animation/assets/AnimationComponentData.h>
#include <framework/interface/Interface.h>

namespace sky::animation::editor {

    namespace {
        using namespace mcp_internal;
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

        constexpr std::string_view kProviderId = "animation";

        class DirectAddComponentCommand final : public sky::editor::UndoCommand {
        public:
            DirectAddComponentCommand(Uuid worldRuntimeId, Uuid aId, Uuid cType)
                : UndoCommand("MCP: add component"), expectedWorldId(worldRuntimeId), actorId(aId), compType(cType)
            {
            }
            void Do() override
            {
                auto *world = ResolveBoundEditableWorld(expectedWorldId);
                if (auto *actor = world ? world->GetActorByUuid(actorId) : nullptr) {
                    if (!actor->HasComponent(compType)) {
                        actor->AddComponent(compType);
                    }
                }
            }
            void Undo() override
            {
                auto *world = ResolveBoundEditableWorld(expectedWorldId);
                if (auto *actor = world ? world->GetActorByUuid(actorId) : nullptr) {
                    if (actor->HasComponent(compType)) {
                        actor->RemoveComponent(compType);
                    }
                }
            }

        private:
            Uuid expectedWorldId;
            Uuid actorId;
            Uuid compType;
        };

        class DirectSetFieldCommand final : public sky::editor::UndoCommand {
        public:
            DirectSetFieldCommand(Uuid worldRuntimeId, Uuid aId, Uuid cType, std::string field, Any afterVal)
                : UndoCommand("MCP: set field"),
                  expectedWorldId(worldRuntimeId),
                  actorId(aId),
                  compType(cType),
                  fieldName(std::move(field)),
                  after(std::move(afterVal))
            {
            }
            void Do() override
            {
                lastOk      = false;
                auto *world = ResolveBoundEditableWorld(expectedWorldId);
                if (auto *actor = world ? world->GetActorByUuid(actorId) : nullptr) {
                    if (auto *c = actor->GetComponent(compType)) {
                        if (!hasBefore) {
                            if (const auto *dt = c->GetPersistentDataType()) {
                                if (const auto *tn = GetTypeNode(dt->registeredId); tn && tn->members.contains(fieldName)) {
                                    const auto &member = tn->members.at(fieldName);
                                    before             = sky::editor::PropertyDescriptor(c->GetPersistentData(), &member, fieldName, "").GetValue();
                                    hasBefore          = true;
                                }
                            }
                        }
                        lastOk = c->SetPersistentField(fieldName, after);
                    }
                }
            }
            void Undo() override
            {
                if (!hasBefore) {
                    return;
                }
                auto *world = ResolveBoundEditableWorld(expectedWorldId);
                if (auto *actor = world ? world->GetActorByUuid(actorId) : nullptr) {
                    if (auto *c = actor->GetComponent(compType)) {
                        (void)c->SetPersistentField(fieldName, before);
                    }
                }
            }
            bool LastOk() const noexcept { return lastOk; }

        private:
            Uuid        expectedWorldId;
            Uuid        actorId;
            Uuid        compType;
            std::string fieldName;
            Any         after;
            Any         before;
            bool        hasBefore = false;
            bool        lastOk    = false;
        };

        McpStatus ApplyComponentField(EditableSceneContext                     &ctx,
                                      const Uuid                               &actorId,
                                      const Uuid                               &compId,
                                      const std::string                        &fieldName,
                                      const Any                                &value,
                                      std::vector<sky::editor::UndoCommandPtr> &executed)
        {
            if (ctx.UsesSceneDocument()) {
                auto *doc        = ctx.document;
                auto *propSource = doc->GetPropertySource();
                auto *world      = ctx.CurrentWorld();
                auto *actor      = world ? world->GetActorByUuid(actorId) : nullptr;
                auto *comp       = actor ? actor->GetComponent(compId) : nullptr;
                if (propSource == nullptr || comp == nullptr) {
                    return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "component or property source unavailable");
                }
                const auto *dataType = comp->GetPersistentDataType();
                const auto *tn       = dataType ? GetTypeNode(dataType->registeredId) : nullptr;
                if (tn == nullptr || !tn->members.contains(fieldName)) {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown reflected component field: " + fieldName);
                }
                const auto &member = tn->members.at(fieldName);
                sky::editor::PropertyDescriptor desc(comp->GetPersistentData(), &member, fieldName, "");
                if (!propSource->CanEditProperty(actorId, desc)) {
                    return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "property not editable: " + fieldName);
                }
                return RunAndPush(propSource->MakeEditCommand(actorId, desc, value), executed, "failed to edit " + fieldName);
            }
            auto *world = ctx.CurrentWorld();
            if (world == nullptr) {
                return McpStatus::Error(McpErrorCode::CONFLICT_STATE, "world unavailable");
            }
            auto cmd = std::make_unique<DirectSetFieldCommand>(world->GetRuntimeId(), actorId, compId, fieldName, value);
            cmd->Do();
            if (!cmd->LastOk()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "failed to set field " + fieldName);
            }
            executed.push_back(std::move(cmd));
            return McpStatus::Success();
        }

        McpStatus EnsureComponentPresent(EditableSceneContext                     &ctx,
                                         const Uuid                               &actorId,
                                         const Uuid                               &compId,
                                         std::vector<sky::editor::UndoCommandPtr> &executed)
        {
            auto *world = ctx.CurrentWorld();
            auto *actor = world ? world->GetActorByUuid(actorId) : nullptr;
            if (actor == nullptr) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND, "target actor not found");
            }
            if (actor->HasComponent(compId)) {
                return McpStatus::Success();
            }
            if (ctx.UsesSceneDocument()) {
                auto                              *doc = ctx.document;
                sky::editor::SceneComponentRequest req;
                req.operation     = sky::editor::SceneComponentOperation::ADD;
                req.entity        = actorId;
                req.incarnation   = actor->GetIncarnation();
                req.componentType = compId;
                req.revision      = doc->GetEditRevision();
                if (!doc->CanComponent(req)) {
                    return McpStatus::Error(McpErrorCode::CONFLICT_STATE, doc->GetLastError());
                }
                return RunAndPush(doc->MakeComponentCommand(req), executed, "failed to add component");
            }
            return RunAndPush(std::make_unique<DirectAddComponentCommand>(world->GetRuntimeId(), actorId, compId), executed,
                              "failed to add component");
        }

        bool ParseOptionalUuidStrict(std::string_view text, Uuid &out)
        {
            if (text.empty()) {
                out = {};
                return true;
            }
            out = Uuid::CreateFromString(text);
            return static_cast<bool>(out);
        }

        // ---------------- Runtime World Resource ----------------

        McpResourceResult HandleRuntimeWorldResource(const McpResourceReadRequest &)
        {
            World *world = ResolveActiveOrPieWorld();
            rapidjson::Document doc(rapidjson::kObjectType);
            auto               &a = doc.GetAllocator();
            if (world == nullptr) {
                doc.AddMember("active", false, a);
                return McpResourceResult::Ok("sky://animation/runtime/world", ToJson(doc), "application/json");
            }
            doc.AddMember("active", true, a);
            AddStr(doc, "worldRuntimeId", world->GetRuntimeId().ToString(), a);
            doc.AddMember("simulating", world->IsSimulating(), a);

            if (auto *ctrl = Interface<IAnimationInstanceControl>::Get()->GetApi()) {
                const auto tel = ctrl->CollectTelemetry(world);
                doc.AddMember("activeInstances", tel.activeInstances, a);
                doc.AddMember("evaluatedCount", tel.evaluatedCount, a);
                doc.AddMember("attachmentCount", tel.attachmentCount, a);
                doc.AddMember("parallelChunks", tel.parallelChunks, a);
                doc.AddMember("serialFallback", tel.serialFallback, a);
                doc.AddMember("evalCpuMs", tel.evalCpuMs, a);
                doc.AddMember("commitCpuMs", tel.commitCpuMs, a);

                JsonValue arr(rapidjson::kArrayType);
                auto     *poseQuery = Interface<IAnimationPoseQuery>::Get()->GetApi();
                for (const auto &inst : tel.instances) {
                    JsonValue row(rapidjson::kObjectType);
                    AddStr(row, "actorUuid", inst.handle.actor.ToString(), a);
                    row.AddMember("poseRevision", inst.poseRevision, a);
                    row.AddMember("playing", inst.playing, a);
                    row.AddMember("time", inst.time, a);
                    row.AddMember("duration", inst.duration, a);
                    row.AddMember("rate", inst.rate, a);
                    if (inst.activeState) { AddStr(row, "activeState", inst.activeState.ToString(), a); }
                    if (!inst.diagnostic) { AddStr(row, "diagnostic", inst.diagnostic.message, a); }
                    if (poseQuery != nullptr) {
                        const auto sockets = poseQuery->ListSockets(world, inst.handle.actor);
                        JsonValue  sArr(rapidjson::kArrayType);
                        for (const auto &s : sockets) {
                            JsonValue sv(s.name.c_str(), a);
                            sArr.PushBack(sv, a);
                        }
                        row.AddMember("sockets", sArr, a);
                    }
                    arr.PushBack(row, a);
                }
                doc.AddMember("instances", arr, a);
            }
            return McpResourceResult::Ok("sky://animation/runtime/world", ToJson(doc), "application/json");
        }

        // ---------------- Scene & Runtime Tools ----------------

        void ToolSceneEdit(const McpToolInvocation &inv, sky::mcp::McpContinuation done)
        {
            rapidjson::Document args;
            if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") || !args["actorUuid"].IsString()) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'actorUuid' is required")));
                return;
            }
            const Uuid actorId = Uuid::CreateFromString(args["actorUuid"].GetString());
            if (!actorId) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid actorUuid")));
                return;
            }

            EditableSceneContext ctx;
            if (const auto st = RequireEditableScene(ctx); !st) {
                done(McpToolResult::FromError(st));
                return;
            }
            if (ctx.services.beforeSceneEdit) {
                ctx.services.beforeSceneEdit();
            }

            std::vector<sky::editor::UndoCommandPtr> executed;
            auto fail = [&](const McpStatus &st) {
                RollbackCommands(executed);
                if (ctx.services.afterSceneEdit) {
                    ctx.services.afterSceneEdit(false);
                }
                done(McpToolResult::FromError(st));
            };

            if (args.HasMember("animation") || args.HasMember("attachment")) {
                if (ctx.UsesSceneDocument()) {
                    bool enabled = false;
                    if (!(ctx.document->IsSubSystemEnabled("Animation", enabled) && enabled) &&
                        WorldSubSystemRegistry::Get().IsRegistered(Name("Animation"))) {
                        if (const auto st = RunAndPush(ctx.document->MakeSubSystemEnabledCommand("Animation", true), executed,
                                                       "failed to enable Animation subsystem");
                            !st) {
                            fail(st);
                            return;
                        }
                    }
                } else if (ctx.world->GetSubSystem(Name("Animation")) == nullptr) {
                    if (auto sub = WorldSubSystemRegistry::Get().Create(Name("Animation"), *ctx.world, Any{})) {
                        ctx.world->AddSubSystem(Name("Animation"), sub.release());
                    }
                }
            }

            auto applyUuidFields = [&](const JsonValue &obj, const Uuid &compId, std::initializer_list<const char *> keys,
                                       const char *prefix) -> McpStatus {
                for (const char *f : keys) {
                    if (!obj.HasMember(f)) { continue; }
                    if (!obj[f].IsString()) {
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string(prefix) + "." + f + " must be string UUID");
                    }
                    Uuid parsed;
                    if (!ParseOptionalUuidStrict(obj[f].GetString(), parsed)) {
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("invalid ") + prefix + "." + f + " UUID");
                    }
                    if (const auto st = ApplyComponentField(ctx, actorId, compId, f, Any(parsed), executed); !st) {
                        return st;
                    }
                }
                return McpStatus::Success();
            };

            // Optional SkeletalMeshComponent binding (ReferencePose / SameActorAnimation / FollowActorPose).
            if (args.HasMember("skeletalMesh") && args["skeletalMesh"].IsObject()) {
                const auto &sm     = args["skeletalMesh"];
                const Uuid  compId = MakeComponentTypeId("SkeletalMeshComponent");
                if (const auto st = EnsureComponentPresent(ctx, actorId, compId, executed); !st) { fail(st); return; }
                if (const auto st = applyUuidFields(sm, compId, {"mesh", "skin", "skeleton", "material", "poseTargetActor"}, "skeletalMesh"); !st) {
                    fail(st);
                    return;
                }
                if (sm.HasMember("pose") && sm["pose"].IsString()) {
                    const std::string_view p = sm["pose"].GetString();
                    uint8_t                v = 0;
                    if (p == "ReferencePose")           { v = 0; }
                    else if (p == "SameActorAnimation") { v = 1; }
                    else if (p == "FollowActorPose")    { v = 2; }
                    else { fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid skeletalMesh.pose")); return; }
                    if (const auto *tn = SerializationContext::Get()->FindType("SkeletalPoseMode")) {
                        if (const auto st = ApplyComponentField(ctx, actorId, compId, "pose", Any::Create(tn->info, &v), executed); !st) {
                            fail(st);
                            return;
                        }
                    }
                }
            }

            // Optional AnimationComponent binding.
            if (args.HasMember("animation") && args["animation"].IsObject()) {
                const auto &an     = args["animation"];
                const Uuid  compId = MakeComponentTypeId(kAnimationComponentName);
                if (const auto st = EnsureComponentPresent(ctx, actorId, compId, executed); !st) { fail(st); return; }
                if (const auto st = applyUuidFields(an, compId, {"skeleton", "clip", "graph"}, "animation"); !st) { fail(st); return; }
                if (an.HasMember("mode") && an["mode"].IsString()) {
                    const std::string_view m    = an["mode"].GetString();
                    AnimationMode          mode = AnimationMode::Clip;
                    if (m == "Clip")               { mode = AnimationMode::Clip; }
                    else if (m == "Graph")         { mode = AnimationMode::Graph; }
                    else if (m == "ReferencePose") { mode = AnimationMode::ReferencePose; }
                    else { fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid animation.mode")); return; }
                    if (const auto st = ApplyComponentField(ctx, actorId, compId, "mode", Any(mode), executed); !st) { fail(st); return; }
                }
                for (const char *bKey : {"autoplay", "loop"}) {
                    if (an.HasMember(bKey)) {
                        if (!an[bKey].IsBool()) {
                            fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, std::string("animation.") + bKey + " must be bool"));
                            return;
                        }
                        if (const auto st = ApplyComponentField(ctx, actorId, compId, bKey, Any(an[bKey].GetBool()), executed); !st) {
                            fail(st);
                            return;
                        }
                    }
                }
                if (an.HasMember("playRate")) {
                    float rate = 1.f;
                    if (!TryReadFiniteFloat(an["playRate"], rate) || rate < 0.f) {
                        fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "animation.playRate must be finite and non-negative"));
                        return;
                    }
                    if (const auto st = ApplyComponentField(ctx, actorId, compId, "playRate", Any(rate), executed); !st) { fail(st); return; }
                }
            }

            // Optional SocketAttachmentComponent binding.
            if (args.HasMember("attachment") && args["attachment"].IsObject()) {
                const auto &at     = args["attachment"];
                const Uuid  compId = MakeComponentTypeId(kSocketAttachmentComponentName);
                if (const auto st = EnsureComponentPresent(ctx, actorId, compId, executed); !st) { fail(st); return; }

                if (at.HasMember("targetActorUuid")) {
                    if (!at["targetActorUuid"].IsString()) {
                        fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "attachment.targetActorUuid must be string"));
                        return;
                    }
                    Uuid targetId;
                    if (!ParseOptionalUuidStrict(at["targetActorUuid"].GetString(), targetId)) {
                        fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid attachment.targetActorUuid"));
                        return;
                    }
                    if (targetId == actorId) {
                        fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "actor cannot attach to itself"));
                        return;
                    }
                    if (const auto st = ApplyComponentField(ctx, actorId, compId, "targetActor", Any(targetId), executed); !st) { fail(st); return; }
                }
                if (at.HasMember("targetKind") && at["targetKind"].IsString()) {
                    const std::string_view k    = at["targetKind"].GetString();
                    AttachmentTargetKind   kind = AttachmentTargetKind::Socket;
                    if (k == "Socket")     { kind = AttachmentTargetKind::Socket; }
                    else if (k == "Bone")  { kind = AttachmentTargetKind::Bone; }
                    else { fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "attachment.targetKind must be Socket or Bone")); return; }
                    if (const auto st = ApplyComponentField(ctx, actorId, compId, "targetKind", Any(kind), executed); !st) { fail(st); return; }
                }
                if (at.HasMember("targetName") && at["targetName"].IsString()) {
                    if (const auto st = ApplyComponentField(ctx, actorId, compId, "targetName", Any(std::string(at["targetName"].GetString())), executed);
                        !st) {
                        fail(st);
                        return;
                    }
                }
                if (at.HasMember("localOffset") && at["localOffset"].IsObject()) {
                    const auto &lo = at["localOffset"];
                    Transform   tr;
                    if (lo.HasMember("translation") && !TryParseVec3(lo["translation"], tr.translation)) {
                        fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid localOffset.translation"));
                        return;
                    }
                    if (lo.HasMember("eulerDeg")) {
                        Vector3 deg;
                        if (!TryParseVec3(lo["eulerDeg"], deg)) {
                            fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid localOffset.eulerDeg"));
                            return;
                        }
                        tr.rotation.FromEulerYZX(deg);
                    } else if (lo.HasMember("rotation") && !TryParseQuat(lo["rotation"], tr.rotation)) {
                        fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid localOffset.rotation"));
                        return;
                    }
                    if (lo.HasMember("scale") && !TryParseVec3(lo["scale"], tr.scale)) {
                        fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid localOffset.scale"));
                        return;
                    }
                    if (const auto st = ApplyComponentField(ctx, actorId, compId, "localOffset", Any(tr), executed); !st) { fail(st); return; }
                }
                if (at.HasMember("enabled")) {
                    if (!at["enabled"].IsBool()) {
                        fail(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "attachment.enabled must be bool"));
                        return;
                    }
                    if (const auto st = ApplyComponentField(ctx, actorId, compId, "enabled", Any(at["enabled"].GetBool()), executed); !st) {
                        fail(st);
                        return;
                    }
                }
            }

            if (!executed.empty()) {
                sky::editor::EditorCore::GetCommandService().Execute(
                    std::make_unique<PreExecutedBatchCommand>("MCP: animation_scene_edit", std::move(executed)));
            }
            if (ctx.services.afterSceneEdit) {
                ctx.services.afterSceneEdit(true);
            }
            sky::editor::EditorCore::GetPropertyChanges().Notify();
            if (auto *reg = McpRegistry::Get()) {
                reg->NotifyResourceUpdated("sky://animation/runtime/world");
            }

            LOG_I(AUDIT_TAG, "animation_scene_edit actor=%s", actorId.ToString().c_str());

            rapidjson::Document out(rapidjson::kObjectType);
            auto               &a = out.GetAllocator();
            AddStr(out, "actorUuid", actorId.ToString(), a);
            out.AddMember("ok", true, a);
            done(McpToolResult::OkJson(ToJson(out)));
        }

        void ToolPreview(const McpToolInvocation &inv, sky::mcp::McpContinuation done)
        {
            rapidjson::Document args;
            if (!ParseObjectArgs(inv.argumentsJson, args) || !args.HasMember("actorUuid") || !args["actorUuid"].IsString()) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'actorUuid' is required")));
                return;
            }
            const Uuid actorId = Uuid::CreateFromString(args["actorUuid"].GetString());
            World     *world   = ResolveActiveOrPieWorld();
            auto      *ctrl    = Interface<IAnimationInstanceControl>::Get()->GetApi();
            if (world == nullptr || ctrl == nullptr) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::CONFLICT_STATE, "world or IAnimationInstanceControl unavailable")));
                return;
            }

            auto status = ctrl->Find(world, actorId);
            if (!status.handle.generation) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::NOT_FOUND, "actor has no active animation instance")));
                return;
            }

            if (args.HasMember("parameters")) {
                if (!args["parameters"].IsObject()) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'parameters' must be an object")));
                    return;
                }
                for (auto it = args["parameters"].MemberBegin(); it != args["parameters"].MemberEnd(); ++it) {
                    const std::string_view pName(it->name.GetString(), it->name.GetStringLength());
                    AnimationStatus        ps;
                    if (it->value.IsBool()) {
                        ps = ctrl->SetParameterByName(status.handle, pName, AnimationParam(it->value.GetBool()));
                    } else if (it->value.IsInt()) {
                        ps = ctrl->SetParameterByName(status.handle, pName, AnimationParam(static_cast<int32_t>(it->value.GetInt())));
                        if (!ps) {
                            // Allow integer JSON literals (e.g. `1`) to bind cleanly to Float parameters.
                            const AnimationStatus asFloat =
                                ctrl->SetParameterByName(status.handle, pName, AnimationParam(static_cast<float>(it->value.GetInt())));
                            if (asFloat) {
                                ps = asFloat;
                            }
                        }
                    } else if (it->value.IsNumber()) {
                        float fv = 0.f;
                        if (!TryReadFiniteFloat(it->value, fv)) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "parameter float value must be finite")));
                            return;
                        }
                        ps = ctrl->SetParameterByName(status.handle, pName, AnimationParam(fv));
                    } else if (it->value.IsArray() && it->value.Size() == 3) {
                        Vector3 v;
                        if (!TryParseVec3(it->value, v)) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "parameter Vec3 value must be 3 finite numbers")));
                            return;
                        }
                        ps = ctrl->SetParameterByName(status.handle, pName, AnimationParam(v));
                    } else {
                        done(McpToolResult::FromError(
                            McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unsupported parameter value type for " + std::string(pName))));
                        return;
                    }
                    if (!ps) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, ps.message)));
                        return;
                    }
                }
            }
            if (args.HasMember("trigger")) {
                if (!args["trigger"].IsString()) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'trigger' must be string")));
                    return;
                }
                if (const auto ts = ctrl->FireTrigger(status.handle, args["trigger"].GetString()); !ts) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, ts.message)));
                    return;
                }
            }
            if (args.HasMember("action") && args["action"].IsString()) {
                const std::string_view act = args["action"].GetString();
                float                  val = 0.f;
                if (args.HasMember("value") && !TryReadFiniteFloat(args["value"], val)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "preview 'value' must be finite number")));
                    return;
                }
                AnimationControlOp     op  = AnimationControlOp::EvaluateNow;
                if (act == "play")             { op = AnimationControlOp::Play; }
                else if (act == "pause")       { op = AnimationControlOp::Pause; }
                else if (act == "stop")        { op = AnimationControlOp::Stop; }
                else if (act == "seek")        { op = AnimationControlOp::Seek; }
                else if (act == "set_rate")    { op = AnimationControlOp::SetRate; }
                else if (act == "reload")      { op = AnimationControlOp::Reload; }
                else if (act == "evaluate")    { op = AnimationControlOp::EvaluateNow; }
                else {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown preview action")));
                    return;
                }
                if (const auto cs = ctrl->Control(status.handle, op, val); !cs) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, cs.message)));
                    return;
                }
            }

            status = ctrl->Find(world, actorId);
            rapidjson::Document out(rapidjson::kObjectType);
            auto               &a = out.GetAllocator();
            AddStr(out, "actorUuid", actorId.ToString(), a);
            out.AddMember("poseRevision", status.poseRevision, a);
            out.AddMember("playing", status.playing, a);
            out.AddMember("time", status.time, a);
            out.AddMember("duration", status.duration, a);
            out.AddMember("rate", status.rate, a);
            if (status.activeState) { AddStr(out, "activeState", status.activeState.ToString(), a); }

            if (auto *poseQuery = Interface<IAnimationPoseQuery>::Get()->GetApi();
                poseQuery != nullptr && args.HasMember("querySockets") && args["querySockets"].IsArray()) {
                JsonValue sObj(rapidjson::kObjectType);
                for (const auto &sv : args["querySockets"].GetArray()) {
                    if (!sv.IsString()) { continue; }
                    const auto q = poseQuery->QuerySocketTransform(world, actorId, Name(sv.GetString()));
                    if (q.status) {
                        JsonValue pos(rapidjson::kArrayType);
                        pos.PushBack(q.worldMatrix[3][0], a).PushBack(q.worldMatrix[3][1], a).PushBack(q.worldMatrix[3][2], a);
                        sObj.AddMember(JsonValue(sv.GetString(), a), pos, a);
                    }
                }
                out.AddMember("socketWorldPositions", sObj, a);
            }

            done(McpToolResult::OkJson(ToJson(out)));
        }
    } // namespace

    std::string_view AnimationMcpProvider::GetProviderId() const
    {
        return kProviderId;
    }

    bool AnimationMcpProvider::Register(McpRegistry &reg)
    {
        bool ok = RegisterAnimationMcpAssetSurface(reg, kProviderId);

        ok &= reg.RegisterResource(kProviderId,
                                   McpResourceDesc{"sky://animation/runtime/world", false, "Animation Runtime World",
                                                   "Live animation instance states, parallel eval telemetry, and socket lists for active world",
                                                   "application/json", McpPermissionTier::READ_ONLY},
                                   HandleRuntimeWorldResource);

        ok &= reg.RegisterTool(
            kProviderId,
            McpToolDesc{"animation_scene_edit",
                        "Bind SkeletalMeshComponent (ReferencePose/SameActorAnimation/FollowActorPose), AnimationComponent, and/or SocketAttachmentComponent on an actor in one undoable transaction",
                        R"({"type":"object","required":["actorUuid"],"properties":{"actorUuid":{"type":"string"},"skeletalMesh":{"type":"object"},"animation":{"type":"object"},"attachment":{"type":"object"}}})",
                        McpPermissionTier::EDITOR_SAFE, false, false, false, false, 10000},
            ToolSceneEdit);

        ok &= reg.RegisterTool(
            kProviderId,
            McpToolDesc{"animation_preview",
                        "Control playback (play/pause/stop/seek/set_rate/reload/evaluate), set Graph parameters/triggers, and query live socket world positions",
                        R"({"type":"object","required":["actorUuid"],"properties":{"actorUuid":{"type":"string"},"action":{"type":"string","enum":["play","pause","stop","seek","set_rate","reload","evaluate"]},"value":{"type":"number"},"parameters":{"type":"object"},"trigger":{"type":"string"},"querySockets":{"type":"array","items":{"type":"string"}}}})",
                        McpPermissionTier::EDITOR_SAFE, false, false, false, false, 10000},
            ToolPreview);

        return ok;
    }

    void AnimationMcpProvider::Unregister(McpRegistry &reg)
    {
        reg.UnregisterByOwner(kProviderId);
    }

} // namespace sky::animation::editor
