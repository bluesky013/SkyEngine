#include "AnimationMcpHelpers.h"

#include <animation/assets/AnimationComponentData.h>
#include <animation/assets/GraphAsset.h>
#include <animation/assets/SkinRigRecipe.h>
#include <animation/authoring/AutoSkinning.h>
#include <animation/authoring/ClipAuthoring.h>
#include <animation/core/AnimationMath.h>
#include <animation/core/AnimationPose.h>
#include <animation/graph/GraphDefinition.h>
#include <mcp/McpSchemaBuilder.h>

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace sky::animation::editor::mcp_internal {

    namespace {
        using sky::mcp::McpErrorCode;
        using sky::mcp::McpPermissionTier;
        using sky::mcp::McpRegistry;
        using sky::mcp::McpResourceDesc;
        using sky::mcp::McpResourceReadRequest;
        using sky::mcp::McpResourceResult;
        using sky::mcp::McpSchemaBuilder;
        using sky::mcp::McpStatus;
        using sky::mcp::McpToolDesc;
        using sky::mcp::McpToolInvocation;
        using sky::mcp::McpToolResult;

        void AddEnumList(JsonValue &obj, const char *key, std::initializer_list<const char *> items, JsonAlloc &alloc)
        {
            JsonValue arr(rapidjson::kArrayType);
            for (const char *s : items) {
                JsonValue v(s, alloc);
                arr.PushBack(v, alloc);
            }
            obj.AddMember(JsonValue(key, alloc), arr, alloc);
        }

        bool ParseFkEditsArray(const JsonValue &arr, std::vector<BoneKeyframeEdit> &out, std::string &err)
        {
            if (!arr.IsArray()) {
                err = "fkEdits must be an array";
                return false;
            }
            for (const auto &v : arr.GetArray()) {
                if (!v.IsObject() || !v.HasMember("bone") || !v["bone"].IsString() || !v.HasMember("frame") || !v["frame"].IsInt()) {
                    err = "fkEdit requires string 'bone' and integer 'frame'";
                    return false;
                }
                BoneKeyframeEdit e;
                e.boneName = v["bone"].GetString();
                e.frame    = v["frame"].GetInt();
                if (v.HasMember("absolute") && v["absolute"].IsBool()) {
                    e.absolute = v["absolute"].GetBool();
                }
                if (v.HasMember("position")) {
                    if (!TryParseVec3(v["position"], e.posDelta)) {
                        err = "fkEdit.position must be [x,y,z]";
                        return false;
                    }
                    e.hasPos = true;
                }
                if (v.HasMember("eulerDeg")) {
                    if (!TryParseVec3(v["eulerDeg"], e.eulerDeg)) {
                        err = "fkEdit.eulerDeg must be [x,y,z] degrees";
                        return false;
                    }
                    e.hasEulerDeg = true;
                }
                if (v.HasMember("scale")) {
                    if (!TryParseVec3(v["scale"], e.scale)) {
                        err = "fkEdit.scale must be [x,y,z]";
                        return false;
                    }
                    e.hasScale = true;
                }
                out.push_back(std::move(e));
            }
            return true;
        }

        bool ParsePoseKeysArray(const JsonValue &arr, std::vector<SemanticPoseKeyframe> &out, std::string &err)
        {
            if (!arr.IsArray()) {
                err = "poseKeys must be an array";
                return false;
            }
            for (const auto &v : arr.GetArray()) {
                if (!v.IsObject() || !v.HasMember("frame") || !v["frame"].IsInt()) {
                    err = "poseKey requires integer 'frame'";
                    return false;
                }
                SemanticPoseKeyframe pk;
                pk.frame = v["frame"].GetInt();
                if (v.HasMember("fkEdits")) {
                    if (!ParseFkEditsArray(v["fkEdits"], pk.fkEdits, err)) {
                        return false;
                    }
                }
                if (v.HasMember("ikGoals") && v["ikGoals"].IsArray()) {
                    for (const auto &g : v["ikGoals"].GetArray()) {
                        if (!g.IsObject() || !g.HasMember("rootBone") || !g["rootBone"].IsString() ||
                            !g.HasMember("midBone") || !g["midBone"].IsString() || !g.HasMember("tipBone") || !g["tipBone"].IsString() ||
                            !g.HasMember("target")) {
                            err = "ikGoal requires rootBone, midBone, tipBone, target";
                            return false;
                        }
                        PoseKeyIkGoal goal;
                        goal.rootBone = g["rootBone"].GetString();
                        goal.midBone  = g["midBone"].GetString();
                        goal.tipBone  = g["tipBone"].GetString();
                        if (!TryParseVec3(g["target"], goal.targetModelPos)) {
                            err = "ikGoal.target must be [x,y,z]";
                            return false;
                        }
                        if (g.HasMember("pole")) {
                            if (!TryParseVec3(g["pole"], goal.poleModelPos)) {
                                err = "ikGoal.pole must be [x,y,z]";
                                return false;
                            }
                            goal.usePole = true;
                        }
                        if (g.HasMember("weight") && !TryReadFiniteFloat(g["weight"], goal.weight)) {
                            err = "ikGoal.weight must be finite number";
                            return false;
                        }
                        pk.ikGoals.push_back(std::move(goal));
                    }
                }
                if (v.HasMember("lookAtGoals") && v["lookAtGoals"].IsArray()) {
                    for (const auto &g : v["lookAtGoals"].GetArray()) {
                        if (!g.IsObject() || !g.HasMember("bone") || !g["bone"].IsString() || !g.HasMember("target")) {
                            err = "lookAtGoal requires bone and target";
                            return false;
                        }
                        PoseKeyLookAtGoal goal;
                        goal.boneName = g["bone"].GetString();
                        if (!TryParseVec3(g["target"], goal.targetModelPos)) {
                            err = "lookAtGoal.target must be [x,y,z]";
                            return false;
                        }
                        if (g.HasMember("forward") && !TryParseVec3(g["forward"], goal.forwardLocal)) {
                            err = "lookAtGoal.forward must be [x,y,z]";
                            return false;
                        }
                        if (g.HasMember("maxAngleDeg") && !TryReadFiniteFloat(g["maxAngleDeg"], goal.maxAngleDeg)) {
                            err = "lookAtGoal.maxAngleDeg must be finite number";
                            return false;
                        }
                        if (g.HasMember("weight") && !TryReadFiniteFloat(g["weight"], goal.weight)) {
                            err = "lookAtGoal.weight must be finite number";
                            return false;
                        }
                        pk.lookAtGoals.push_back(std::move(goal));
                    }
                }
                if (v.HasMember("footLocks") && v["footLocks"].IsArray()) {
                    for (const auto &g : v["footLocks"].GetArray()) {
                        if (!g.IsObject() || !g.HasMember("upperLeg") || !g["upperLeg"].IsString() ||
                            !g.HasMember("lowerLeg") || !g["lowerLeg"].IsString() || !g.HasMember("foot") || !g["foot"].IsString() ||
                            !g.HasMember("target")) {
                            err = "footLock requires upperLeg, lowerLeg, foot, target";
                            return false;
                        }
                        PoseKeyFootLock lock;
                        lock.upperLegBone = g["upperLeg"].GetString();
                        lock.lowerLegBone = g["lowerLeg"].GetString();
                        lock.footBone     = g["foot"].GetString();
                        if (!TryParseVec3(g["target"], lock.lockTarget)) {
                            err = "footLock.target must be [x,y,z]";
                            return false;
                        }
                        if (g.HasMember("kneePole") && !TryParseVec3(g["kneePole"], lock.kneePole)) {
                            err = "footLock.kneePole must be [x,y,z]";
                            return false;
                        }
                        if (g.HasMember("groundY") && !TryReadFiniteFloat(g["groundY"], lock.groundY)) {
                            err = "footLock.groundY must be finite number";
                            return false;
                        }
                        if (g.HasMember("weight") && !TryReadFiniteFloat(g["weight"], lock.weight)) {
                            err = "footLock.weight must be finite number";
                            return false;
                        }
                        pk.footLocks.push_back(std::move(lock));
                    }
                }
                out.push_back(std::move(pk));
            }
            return true;
        }

        // ---------------- Resource Handlers ----------------

        McpResourceResult HandleSchemaResource(const McpResourceReadRequest &)
        {
            rapidjson::Document doc(rapidjson::kObjectType);
            auto               &alloc = doc.GetAllocator();

            doc.AddMember("schemaVersion", 3u, alloc);
            JsonValue limits(rapidjson::kObjectType);
            limits.AddMember("maxBones", ANIM_MAX_BONE, alloc);
            limits.AddMember("maxSkinInfluencesPerVertex", 4u, alloc);
            limits.AddMember("maxSkinVertices", 250000u, alloc);
            limits.AddMember("maxClipFrames", 36000u, alloc);
            limits.AddMember("maxGraphNodes", 4096u, alloc);
            doc.AddMember("limits", limits, alloc);

            AddEnumList(doc, "skinSolverModes", {"rigid_parts", "bone_capsule", "geodesic_voxel"}, alloc);
            AddEnumList(doc, "proceduralClipPresets",
                        {"idle_breathe", "walk_cycle", "run_cycle", "jump_arc", "swing_attack", "hit_react"}, alloc);
            AddEnumList(doc, "graphNodeKinds",
                        {"Clip", "RefPose", "Blend2", "BlendSpace1D", "BlendSpace2D", "LayeredBoneBlend", "AdditiveBlend",
                         "SaveCachedPose", "UseCachedPose", "Slot", "ModifyBone", "TwoBoneIK", "LookAt", "FABRIK", "StateMachine", "Output"},
                        alloc);
            AddEnumList(doc, "graphParameterTypes", {"Bool", "Int", "Float", "Trigger", "Vec3"}, alloc);
            AddEnumList(doc, "socketScaleRules", {"InheritBone", "IgnoreBoneScale", "UnitScale"}, alloc);

            // Live reflection schemas generated directly from SerializationContext.
            JsonValue reflected(rapidjson::kObjectType);
            for (const char *typeName : {"AnimationComponentData", "SocketAttachmentComponentData"}) {
                if (const auto *tn = SerializationContext::Get()->FindType(typeName)) {
                    std::string schemaStr;
                    if (!McpSchemaBuilder::BuildTypeSchemaJson(*tn, schemaStr)) {
                        continue;
                    }
                    rapidjson::Document tmp;
                    tmp.Parse(schemaStr.data(), schemaStr.size());
                    if (!tmp.HasParseError()) {
                        JsonValue copy;
                        copy.CopyFrom(tmp, alloc);
                        reflected.AddMember(JsonValue(typeName, alloc), copy, alloc);
                    }
                }
            }
            doc.AddMember("components", reflected, alloc);
            return McpResourceResult::Ok("sky://animation/schema", ToJson(doc), "application/json");
        }

        McpResourceResult HandleAssetsResource(const McpResourceReadRequest &req)
        {
            auto *catalog = sky::editor::EditorAssetCatalog::Get();
            if (catalog == nullptr) {
                return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "EditorAssetCatalog unavailable"));
            }
            rapidjson::Document doc(rapidjson::kObjectType);
            auto               &alloc = doc.GetAllocator();
            JsonValue           arr(rapidjson::kArrayType);

            const auto items = catalog->Gather("");
            for (const auto &it : items) {
                const bool isAnim = (it.type == "AuroraSkeleton" || it.type == "AuroraSkin" || it.type == "AnimationClip" ||
                                     it.type == "AnimationGraph" || it.path.ends_with(".skinrig") || it.path.ends_with(".anim") ||
                                     it.path.ends_with(".skeleton") || it.path.ends_with(".graph"));
                if (!isAnim) {
                    continue;
                }
                JsonValue row(rapidjson::kObjectType);
                AddStr(row, "uuid", it.uuid.ToString(), alloc);
                AddStr(row, "type", it.type, alloc);
                AddStr(row, "path", it.path, alloc);
                AddStr(row, "cookState", CookStateStr(it.state), alloc);
                arr.PushBack(row, alloc);
            }
            doc.AddMember("count", static_cast<uint64_t>(arr.Size()), alloc);
            doc.AddMember("assets", arr, alloc);
            return McpResourceResult::Ok("sky://animation/assets", ToJson(doc), "application/json");
        }

        McpResourceResult HandleSkeletonResource(const McpResourceReadRequest &req)
        {
            const auto it = req.pathParams.find("assetUuid");
            if (it == req.pathParams.end()) {
                return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing assetUuid"));
            }
            const Uuid   id = Uuid::CreateFromString(it->second);
            SkeletonPtr  skeleton;
            SkeletonData data;
            if (const auto st = LoadSkeletonForAuthoring(id, skeleton, &data); !st) {
                return McpResourceResult::FromError(req.uri, st);
            }

            std::string sourceJson;
            WriteSkeletonSource(data, sourceJson);
            rapidjson::Document doc(rapidjson::kObjectType);
            auto               &alloc = doc.GetAllocator();
            AddStr(doc, "assetUuid", id.ToString(), alloc);
            doc.AddMember("boneCount", static_cast<uint64_t>(skeleton->GetNumBones()), alloc);
            doc.AddMember("socketCount", static_cast<uint64_t>(skeleton->GetSockets().size()), alloc);
            doc.AddMember("layoutSignature", skeleton->GetLayoutSignature(), alloc);
            doc.AddMember("socketRevision", skeleton->GetSocketRevision(), alloc);
            doc.AddMember("parentFirstOrder", skeleton->IsParentFirstOrder(), alloc);

            rapidjson::Document srcDoc;
            srcDoc.Parse(sourceJson.data(), sourceJson.size());
            if (!srcDoc.HasParseError()) {
                JsonValue copy;
                copy.CopyFrom(srcDoc, alloc);
                doc.AddMember("source", copy, alloc);
            }
            return McpResourceResult::Ok(req.uri, ToJson(doc), "application/json");
        }

        McpResourceResult HandleClipResource(const McpResourceReadRequest &req)
        {
            const auto it = req.pathParams.find("assetUuid");
            if (it == req.pathParams.end()) {
                return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing assetUuid"));
            }
            const Uuid           id = Uuid::CreateFromString(it->second);
            std::string          text;
            AnimationClip        parsedClip;
            AnimClipPtr          loadedClip;
            const AnimationClip *clipPtr = nullptr;
            Uuid                 skelUuid;
            AnimAclBuildHint     aclHint;

            if (ReadAssetSourceText(id, text) && ParseAnimJsonSource(text, parsedClip, skelUuid, aclHint)) {
                clipPtr = &parsedClip;
            } else if (auto *mgr = AssetManager::Get()) {
                if (const auto asset = mgr->LoadAsset<AnimationClip>(id, AssetLoadPolicy::ProductsOnly)) {
                    asset->BlockUntilLoaded();
                    AnimationStatus st;
                    if (asset->IsLoaded() && asset->Data().IsLoadValid() &&
                        (loadedClip = FetchOrCreateAnimationClipByAsset(asset, &st), loadedClip)) {
                        clipPtr  = loadedClip.Get();
                        skelUuid = asset->Data().skeleton;
                    } else {
                        return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::NOT_FOUND, "clip asset could not be loaded"));
                    }
                } else {
                    return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::NOT_FOUND, "clip asset not found"));
                }
            }
            if (clipPtr == nullptr) {
                return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::NOT_FOUND, "clip asset not found"));
            }
            const auto &clip = *clipPtr;

            rapidjson::Document doc(rapidjson::kObjectType);
            auto               &alloc = doc.GetAllocator();
            AddStr(doc, "assetUuid", id.ToString(), alloc);
            AddStr(doc, "name", clip.GetName().GetStr(), alloc);
            if (skelUuid) {
                AddStr(doc, "skeleton", skelUuid.ToString(), alloc);
            }
            doc.AddMember("frameRate", clip.GetFrameRate(), alloc);
            doc.AddMember("frameCount", clip.GetFrameCount(), alloc);
            doc.AddMember("duration", clip.GetDuration(), alloc);
            doc.AddMember("aclCompressed", clip.HasCompressedPayload(), alloc);

            JsonValue trArr(rapidjson::kArrayType);
            for (const auto &t : clip.GetTracks()) {
                JsonValue row(rapidjson::kObjectType);
                AddStr(row, "bone", t.boneName.GetStr(), alloc);
                row.AddMember("posKeys", static_cast<uint64_t>(t.position.Size()), alloc);
                row.AddMember("rotKeys", static_cast<uint64_t>(t.rotation.Size()), alloc);
                row.AddMember("scaleKeys", static_cast<uint64_t>(t.scale.Size()), alloc);
                trArr.PushBack(row, alloc);
            }
            doc.AddMember("tracks", trArr, alloc);

            JsonValue evArr(rapidjson::kArrayType);
            for (const auto &e : clip.GetEvents()) {
                JsonValue row(rapidjson::kObjectType);
                AddStr(row, "name", e.name.GetStr(), alloc);
                row.AddMember("time", e.time, alloc);
                AddStr(row, "payload", e.payloadJson, alloc);
                evArr.PushBack(row, alloc);
            }
            doc.AddMember("events", evArr, alloc);
            return McpResourceResult::Ok(req.uri, ToJson(doc), "application/json");
        }

        McpResourceResult HandleGraphResource(const McpResourceReadRequest &req)
        {
            const auto it = req.pathParams.find("assetUuid");
            if (it == req.pathParams.end()) {
                return McpResourceResult::FromError(req.uri, McpStatus::Error(McpErrorCode::INVALID_REQUEST, "missing assetUuid"));
            }
            const Uuid  id = Uuid::CreateFromString(it->second);
            std::string text;
            if (const auto st = ReadAssetSourceText(id, text); !st) {
                return McpResourceResult::FromError(req.uri, st);
            }
            GraphSource src;
            const auto  parseVal = ParseGraphSource(text, src, id);
            CookedGraph cooked;
            const auto  compVal = CompileGraphDefinition(src.definition, cooked);

            rapidjson::Document doc(rapidjson::kObjectType);
            auto               &alloc = doc.GetAllocator();
            AddStr(doc, "assetUuid", id.ToString(), alloc);
            doc.AddMember("valid", static_cast<bool>(parseVal) && static_cast<bool>(compVal), alloc);

            JsonValue diags(rapidjson::kArrayType);
            for (const auto &d : compVal.diagnostics) {
                JsonValue row(rapidjson::kObjectType);
                AddStr(row, "message", d.message, alloc);
                if (d.node) { AddStr(row, "node", d.node.ToString(), alloc); }
                if (d.state) { AddStr(row, "state", d.state.ToString(), alloc); }
                if (d.transition) { AddStr(row, "transition", d.transition.ToString(), alloc); }
                diags.PushBack(row, alloc);
            }
            doc.AddMember("diagnostics", diags, alloc);

            std::string canonical;
            if (WriteGraphSource(src, canonical, false)) {
                rapidjson::Document tmp;
                tmp.Parse(canonical.data(), canonical.size());
                if (!tmp.HasParseError()) {
                    JsonValue copy;
                    copy.CopyFrom(tmp, alloc);
                    doc.AddMember("graph", copy, alloc);
                }
            }
            return McpResourceResult::Ok(req.uri, ToJson(doc), "application/json");
        }

        // ---------------- Asset Tool Handlers ----------------

        bool ApplySocketArray(const JsonValue &arr, std::vector<SocketData> &sockets, bool upsert, std::string &err)
        {
            for (const auto &sv : arr.GetArray()) {
                if (!sv.IsObject() || !sv.HasMember("name") || !sv["name"].IsString() || !sv.HasMember("bone") || !sv["bone"].IsString()) {
                    err = "socket entry requires string 'name' and 'bone'";
                    return false;
                }
                SocketData sd;
                sd.name     = Name(sv["name"].GetString());
                sd.boneName = Name(sv["bone"].GetString());
                if (sv.HasMember("translation") && !TryParseVec3(sv["translation"], sd.localOffset.translation)) {
                    err = "invalid socket translation";
                    return false;
                }
                if (sv.HasMember("rotation") && !TryParseQuat(sv["rotation"], sd.localOffset.rotation)) {
                    err = "invalid socket rotation";
                    return false;
                }
                if (sv.HasMember("scale") && !TryParseVec3(sv["scale"], sd.localOffset.scale)) {
                    err = "invalid socket scale";
                    return false;
                }
                if (upsert) {
                    const auto it = std::find_if(sockets.begin(), sockets.end(), [&](const SocketData &e) { return e.name == sd.name; });
                    if (it != sockets.end()) { *it = sd; } else { sockets.push_back(sd); }
                } else {
                    sockets.push_back(sd);
                }
            }
            return true;
        }

        bool ApplyEventsArray(const JsonValue &arr, AnimationClip &clip, std::string &err)
        {
            for (const auto &ev : arr.GetArray()) {
                float evTime = 0.f;
                if (!ev.IsObject() || !ev.HasMember("name") || !ev["name"].IsString() || !ev.HasMember("time") ||
                    !TryReadFiniteFloat(ev["time"], evTime)) {
                    err = "invalid event entry";
                    return false;
                }
                const std::string payload = (ev.HasMember("payload") && ev["payload"].IsString()) ? ev["payload"].GetString() : "";
                if (const auto es = clip.AddEvent({evTime, Name(ev["name"].GetString()), payload}); !es) {
                    err = es.message;
                    return false;
                }
            }
            return true;
        }

        void ToolSkeleton(const McpToolInvocation &inv, sky::mcp::McpContinuation done)
        {
            rapidjson::Document args;
            if (!ParseObjectArgs(inv.argumentsJson, args)) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "arguments must be JSON object")));
                return;
            }
            const bool isEdit = args.HasMember("assetUuid") ||
                                (!args.HasMember("preset") && !args.HasMember("bones") && args.HasMember("path"));

            std::string  savePath;
            Uuid         ownerUuid;
            SkeletonData data;
            uint64_t     origLayout = 0;

            if (isEdit) {
                sky::editor::EditorAssetItem item;
                if (const auto st = ResolveCatalogAsset(args, item); !st) { done(McpToolResult::FromError(st)); return; }
                SkeletonPtr origSkel;
                if (const auto st = LoadSkeletonForAuthoring(item.uuid, origSkel, &data); !st) { done(McpToolResult::FromError(st)); return; }
                savePath   = item.path;
                ownerUuid  = item.uuid;
                origLayout = origSkel->GetLayoutSignature();
            } else {
                if (!args.HasMember("path") || !args["path"].IsString()) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'path' (.skeleton) is required")));
                    return;
                }
                savePath = args["path"].GetString();
                if (!savePath.ends_with(".skeleton")) { savePath += ".skeleton"; }

                if (args.HasMember("preset") && args["preset"].IsString() && std::string_view(args["preset"].GetString()) == "humanoid") {
                    float height = 1.75f;
                    if (args.HasMember("height") && (!TryReadFiniteFloat(args["height"], height) || height <= 0.f)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'height' must be positive finite number")));
                        return;
                    }
                    bool incSockets = true;
                    ParseOptBool(args, "includeDefaultSockets", true, incSockets);
                    data = BuildHumanoidSkeletonPreset(height, incSockets);
                } else {
                    rapidjson::StringBuffer                    buf;
                    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
                    args.Accept(w);
                    if (const auto s = ParseSkeletonSource(std::string_view(buf.GetString(), buf.GetSize()), data); !s) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, s.message)));
                        return;
                    }
                }
            }

            if (args.HasMember("removeSockets") && args["removeSockets"].IsArray()) {
                std::unordered_set<std::string> rm;
                for (const auto &v : args["removeSockets"].GetArray()) {
                    if (v.IsString()) { rm.insert(v.GetString()); }
                }
                std::erase_if(data.sockets, [&](const SocketData &s) { return rm.contains(std::string(s.name.GetStr())); });
            }
            for (const auto &[key, upsert] : {std::pair{"extraSockets", false}, std::pair{"upsertSockets", true}}) {
                if (args.HasMember(key) && args[key].IsArray()) {
                    std::string err;
                    if (!ApplySocketArray(args[key], data.sockets, upsert, err)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err)));
                        return;
                    }
                }
            }

            AnimationStatus buildSt;
            const auto      built = Skeleton::BuildSkeleton(data, &buildSt);
            if (!built) { done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, buildSt.message))); return; }

            std::string json;
            if (const auto ws = WriteSkeletonSource(data, json); !ws) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, ws.message)));
                return;
            }
            bool cook = true;
            ParseOptBool(args, "cook", true, cook);
            Uuid savedUuid;
            bool cookQueued = false;
            if (const auto st = SaveSourceAndQueueCook(savePath, ownerUuid, json, cook, savedUuid, cookQueued); !st) {
                done(McpToolResult::FromError(st));
                return;
            }

            LOG_I(AUDIT_TAG, "animation_skeleton path=%s uuid=%s bones=%zu sockets=%zu", savePath.c_str(), savedUuid.ToString().c_str(),
                  built->GetNumBones(), built->GetSockets().size());

            rapidjson::Document out(rapidjson::kObjectType);
            auto               &a = out.GetAllocator();
            AddStr(out, "assetUuid", savedUuid.ToString(), a);
            AddStr(out, "path", savePath, a);
            out.AddMember("boneCount", static_cast<uint64_t>(built->GetNumBones()), a);
            out.AddMember("socketCount", static_cast<uint64_t>(built->GetSockets().size()), a);
            out.AddMember("layoutSignature", built->GetLayoutSignature(), a);
            if (isEdit) { out.AddMember("layoutPreserved", built->GetLayoutSignature() == origLayout, a); }
            out.AddMember("socketRevision", built->GetSocketRevision(), a);
            out.AddMember("cookQueued", cookQueued, a);
            done(McpToolResult::OkJson(ToJson(out)));
        }

        void ToolSkin(const McpToolInvocation &inv, sky::mcp::McpContinuation done)
        {
            rapidjson::Document args;
            if (!ParseObjectArgs(inv.argumentsJson, args)) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "arguments must be JSON object")));
                return;
            }
            const bool        isEdit = args.HasMember("assetUuid") || !args.HasMember("sourceMesh");
            std::string       savePath;
            Uuid              ownerUuid;
            SkinRigRecipeData recipe;

            if (isEdit) {
                sky::editor::EditorAssetItem item;
                if (const auto st = ResolveCatalogAsset(args, item); !st) { done(McpToolResult::FromError(st)); return; }
                std::string existingText;
                if (const auto st = ReadAssetSourceText(item.uuid, existingText); !st) { done(McpToolResult::FromError(st)); return; }
                if (const auto st = ParseSkinRigRecipe(existingText, recipe); !st) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, st.message)));
                    return;
                }
                savePath  = item.path;
                ownerUuid = item.uuid;
                if (args.HasMember("solverMode") && args["solverMode"].IsString()) { recipe.solverMode = args["solverMode"].GetString(); }
                if (args.HasMember("defaultRadius") && !TryReadFiniteFloat(args["defaultRadius"], recipe.defaultRadius)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid defaultRadius")));
                    return;
                }
                if (args.HasMember("falloffPower") && !TryReadFiniteFloat(args["falloffPower"], recipe.falloffPower)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid falloffPower")));
                    return;
                }
                if (args.HasMember("smoothingIterations") && args["smoothingIterations"].IsUint()) {
                    recipe.smoothingIterations = args["smoothingIterations"].GetUint();
                }
                if (args.HasMember("smoothingStrength") && !TryReadFiniteFloat(args["smoothingStrength"], recipe.smoothingStrength)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid smoothingStrength")));
                    return;
                }
                if (args.HasMember("mirrorX") && args["mirrorX"].IsBool()) { recipe.mirrorX = args["mirrorX"].GetBool(); }
                if (args.HasMember("clearOverrides") && args["clearOverrides"].IsBool() && args["clearOverrides"].GetBool()) {
                    recipe.overrides.clear();
                }
                if (args.HasMember("upsertPartBindings") && args["upsertPartBindings"].IsArray()) {
                    for (const auto &v : args["upsertPartBindings"].GetArray()) {
                        if (v.IsObject() && v.HasMember("part") && v["part"].IsString() && v.HasMember("bone") && v["bone"].IsString()) {
                            const std::string p = v["part"].GetString();
                            const std::string b = v["bone"].GetString();
                            const auto        it = std::find_if(recipe.partBindings.begin(), recipe.partBindings.end(),
                                                                [&](const auto &e) { return e.partName == p; });
                            if (it != recipe.partBindings.end()) { it->boneName = b; } else { recipe.partBindings.push_back({p, b}); }
                        }
                    }
                }
                if (args.HasMember("upsertEnvelopes") && args["upsertEnvelopes"].IsArray()) {
                    for (const auto &v : args["upsertEnvelopes"].GetArray()) {
                        if (!v.IsObject() || !v.HasMember("bone") || !v["bone"].IsString()) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "upsertEnvelopes entry requires string 'bone'")));
                            return;
                        }
                        const std::string    bone = v["bone"].GetString();
                        const auto           it   = std::find_if(recipe.envelopes.begin(), recipe.envelopes.end(),
                                                                 [&](const auto &e) { return e.boneName == bone; });
                        SkinRigEnvelopeEntry env  = (it != recipe.envelopes.end()) ? *it : SkinRigEnvelopeEntry{bone};
                        if ((v.HasMember("radius") && !TryReadFiniteFloat(v["radius"], env.radius)) ||
                            (v.HasMember("falloff") && !TryReadFiniteFloat(v["falloff"], env.falloff)) ||
                            (v.HasMember("tipOffset") && !TryParseVec3(v["tipOffset"], env.tipOffset))) {
                            done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid envelope parameter")));
                            return;
                        }
                        if (it != recipe.envelopes.end()) { *it = env; } else { recipe.envelopes.push_back(env); }
                    }
                }
            } else {
                if (!args.HasMember("path") || !args["path"].IsString()) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'path' (.skinrig) is required")));
                    return;
                }
                savePath = args["path"].GetString();
                if (!savePath.ends_with(".skinrig")) { savePath += ".skinrig"; }
                rapidjson::StringBuffer                    buf;
                rapidjson::Writer<rapidjson::StringBuffer> w(buf);
                args.Accept(w);
                if (const auto st = ParseSkinRigRecipe(std::string_view(buf.GetString(), buf.GetSize()), recipe); !st) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, st.message)));
                    return;
                }
                if (recipe.skeleton) {
                    SkeletonPtr skel;
                    if (const auto st = LoadSkeletonForAuthoring(recipe.skeleton, skel); !st) { done(McpToolResult::FromError(st)); return; }
                }
            }

            std::string canonical;
            if (const auto ws = WriteSkinRigRecipe(recipe, canonical); !ws) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, ws.message)));
                return;
            }
            bool cook = true;
            ParseOptBool(args, "cook", true, cook);
            Uuid savedUuid;
            bool cookQueued = false;
            if (const auto st = SaveSourceAndQueueCook(savePath, ownerUuid, canonical, cook, savedUuid, cookQueued); !st) {
                done(McpToolResult::FromError(st));
                return;
            }

            LOG_I(AUDIT_TAG, "animation_skin path=%s uuid=%s mode=%s", savePath.c_str(), savedUuid.ToString().c_str(), recipe.solverMode.c_str());

            rapidjson::Document out(rapidjson::kObjectType);
            auto               &a = out.GetAllocator();
            AddStr(out, "assetUuid", savedUuid.ToString(), a);
            AddStr(out, "path", savePath, a);
            AddStr(out, "solverMode", recipe.solverMode, a);
            out.AddMember("cookQueued", cookQueued, a);
            done(McpToolResult::OkJson(ToJson(out)));
        }

        void ToolClipInspect(const McpToolInvocation &inv, sky::mcp::McpContinuation done)
        {
            rapidjson::Document args;
            if (!ParseObjectArgs(inv.argumentsJson, args)) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "arguments must be JSON object")));
                return;
            }
            sky::editor::EditorAssetItem item;
            if (const auto st = ResolveCatalogAsset(args, item); !st) {
                done(McpToolResult::FromError(st));
                return;
            }
            std::string      text;
            AnimationClip    clip;
            Uuid             skelUuid;
            AnimAclBuildHint aclHint;
            if (!ReadAssetSourceText(item.uuid, text) || !ParseAnimJsonSource(text, clip, skelUuid, aclHint)) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "clip inspect requires a valid .anim JSON source")));
                return;
            }
            if (args.HasMember("skeletonUuid") && args["skeletonUuid"].IsString() && args["skeletonUuid"].GetStringLength() > 0) {
                skelUuid = Uuid::CreateFromString(args["skeletonUuid"].GetString());
            }
            SkeletonPtr skeleton;
            if (const auto st = LoadSkeletonForAuthoring(skelUuid, skeleton); !st) {
                done(McpToolResult::FromError(st));
                return;
            }

            BoundClipLayout layout;
            if (const auto s = clip.BindToSkeleton(*skeleton, layout); !s) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, s.message)));
                return;
            }

            std::vector<float> sampleTimes;
            if (args.HasMember("frames") && args["frames"].IsArray()) {
                for (const auto &fv : args["frames"].GetArray()) {
                    float frameNum = 0.f;
                    if (!TryReadFiniteFloat(fv, frameNum) || clip.GetFrameRate() <= 0.f) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid frame in 'frames'")));
                        return;
                    }
                    sampleTimes.push_back(frameNum / clip.GetFrameRate());
                }
            } else if (args.HasMember("times") && args["times"].IsArray()) {
                for (const auto &tv : args["times"].GetArray()) {
                    float tVal = 0.f;
                    if (!TryReadFiniteFloat(tv, tVal)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid finite number in 'times'")));
                        return;
                    }
                    sampleTimes.push_back(tVal);
                }
            } else {
                sampleTimes = {0.f, clip.GetDuration() * 0.5f, clip.GetDuration()};
            }
            if (sampleTimes.size() > 1024u) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "sample count exceeds 1024 limit")));
                return;
            }

            std::unordered_set<std::string> boneFilter;
            if (args.HasMember("bones") && args["bones"].IsArray()) {
                for (const auto &bv : args["bones"].GetArray()) {
                    if (bv.IsString()) { boneFilter.insert(bv.GetString()); }
                }
            }

            rapidjson::Document out(rapidjson::kObjectType);
            auto               &a = out.GetAllocator();
            AddStr(out, "assetUuid", item.uuid.ToString(), a);
            out.AddMember("frameRate", clip.GetFrameRate(), a);
            out.AddMember("frameCount", clip.GetFrameCount(), a);
            out.AddMember("duration", clip.GetDuration(), a);

            JsonValue              samplesArr(rapidjson::kArrayType);
            std::vector<Transform> localPose(skeleton->GetNumBones());
            std::vector<Matrix4>   models;

            for (const float t : sampleTimes) {
                if (const auto s = clip.SampleBound(*skeleton, layout, t, localPose); !s) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, s.message)));
                    return;
                }
                if (const auto s = AnimPose::ComputeModelMatrices(*skeleton, localPose, Transform::GetIdentity(), models);
                    !s || models.size() != skeleton->GetNumBones()) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INTERNAL_ERROR, s ? "model matrix count mismatch" : s.message)));
                    return;
                }

                JsonValue sObj(rapidjson::kObjectType);
                sObj.AddMember("time", t, a);
                JsonValue bonesObj(rapidjson::kObjectType);
                for (size_t b = 0; b < skeleton->GetNumBones(); ++b) {
                    const std::string bName(skeleton->GetBoneByIndex(static_cast<BoneIndex>(b))->name.GetStr());
                    if (!boneFilter.empty() && !boneFilter.contains(bName)) {
                        continue;
                    }
                    JsonValue bInfo(rapidjson::kObjectType);
                    JsonValue mp(rapidjson::kArrayType);
                    mp.PushBack(models[b][3][0], a).PushBack(models[b][3][1], a).PushBack(models[b][3][2], a);
                    bInfo.AddMember("modelPos", mp, a);
                    const Vector3 euler = localPose[b].GetRotationEuler();
                    JsonValue     le(rapidjson::kArrayType);
                    le.PushBack(euler.x, a).PushBack(euler.y, a).PushBack(euler.z, a);
                    bInfo.AddMember("localEulerDeg", le, a);
                    bonesObj.AddMember(JsonValue(bName.c_str(), a), bInfo, a);
                }
                sObj.AddMember("bones", bonesObj, a);
                samplesArr.PushBack(sObj, a);
            }
            out.AddMember("samples", samplesArr, a);
            done(McpToolResult::OkJson(ToJson(out)));
        }

        void ToolClip(const McpToolInvocation &inv, sky::mcp::McpContinuation done)
        {
            rapidjson::Document args;
            if (!ParseObjectArgs(inv.argumentsJson, args)) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "arguments must be JSON object")));
                return;
            }
            const bool       isEdit = args.HasMember("assetUuid") || !args.HasMember("skeletonUuid");
            std::string      savePath;
            Uuid             ownerUuid;
            Uuid             skelUuid;
            AnimationClip    clip;
            AnimAclBuildHint aclHint;
            SkeletonPtr      skeleton;

            if (isEdit) {
                sky::editor::EditorAssetItem item;
                if (const auto st = ResolveCatalogAsset(args, item); !st) { done(McpToolResult::FromError(st)); return; }
                std::string text;
                if (const auto st = ReadAssetSourceText(item.uuid, text); !st) { done(McpToolResult::FromError(st)); return; }
                if (const auto s = ParseAnimJsonSource(text, clip, skelUuid, aclHint); !s) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, s.message)));
                    return;
                }
                if (const auto st = LoadSkeletonForAuthoring(skelUuid, skeleton); !st) { done(McpToolResult::FromError(st)); return; }
                savePath  = item.path;
                ownerUuid = item.uuid;
            } else {
                if (!args.HasMember("path") || !args["path"].IsString() || !args["skeletonUuid"].IsString()) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'path' (.anim) and 'skeletonUuid' are required")));
                    return;
                }
                savePath = args["path"].GetString();
                if (!savePath.ends_with(".anim")) { savePath += ".anim"; }
                skelUuid = Uuid::CreateFromString(args["skeletonUuid"].GetString());
                if (const auto st = LoadSkeletonForAuthoring(skelUuid, skeleton); !st) { done(McpToolResult::FromError(st)); return; }

                const float    frameRate  = (args.HasMember("frameRate") && args["frameRate"].IsNumber()) ? static_cast<float>(args["frameRate"].GetDouble()) : 30.f;
                const uint32_t frameCount = (args.HasMember("frameCount") && args["frameCount"].IsUint()) ? args["frameCount"].GetUint() : 30u;
                if (frameCount == 0 || frameCount > 36000u || !std::isfinite(frameRate) || frameRate <= 0.f) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid frameRate or frameCount")));
                    return;
                }
                clip.SetName(Name(args.HasMember("name") && args["name"].IsString() ? args["name"].GetString() : "GeneratedClip"));
                clip.SetFrameRate(frameRate);
                clip.SetSourceFrameCount(frameCount);

                if (args.HasMember("preset") && args["preset"].IsString()) {
                    ProceduralPresetParams pp;
                    if (!ParseProceduralClipPreset(args["preset"].GetString(), pp.preset)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown procedural clip preset")));
                        return;
                    }
                    pp.frameRate  = frameRate;
                    pp.frameCount = frameCount;
                    if (args.HasMember("amplitude") && !TryReadFiniteFloat(args["amplitude"], pp.amplitude)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid 'amplitude'")));
                        return;
                    }
                    if (const auto s = GenerateProceduralClipPreset(*skeleton, pp, clip); !s) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, s.message)));
                        return;
                    }
                }
                if (args.HasMember("poseKeys")) {
                    std::vector<SemanticPoseKeyframe> poseKeys;
                    std::string                       err;
                    if (!ParsePoseKeysArray(args["poseKeys"], poseKeys, err)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err)));
                        return;
                    }
                    bool bakeDense = true;
                    ParseOptBool(args, "bakeDense", true, bakeDense);
                    if (const auto s = BakeSemanticPoseKeyframes(*skeleton, frameRate, frameCount, poseKeys, clip, bakeDense); !s) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, s.message)));
                        return;
                    }
                }
            }

            if (args.HasMember("removeTracks") && args["removeTracks"].IsArray()) {
                for (const auto &v : args["removeTracks"].GetArray()) {
                    if (v.IsString()) { clip.RemoveTrack(Name(v.GetString())); }
                }
            }
            if (args.HasMember("fkEdits")) {
                std::vector<BoneKeyframeEdit> edits;
                std::string                   err;
                if (!ParseFkEditsArray(args["fkEdits"], edits, err)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err)));
                    return;
                }
                if (const auto s = ApplyBoneKeyframeEdits(*skeleton, edits, clip); !s) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, s.message)));
                    return;
                }
            }
            if (args.HasMember("op") && args["op"].IsString()) {
                const std::string_view op = args["op"].GetString();
                AnimationClip          processed;
                AnimationStatus        opSt;
                if (op == "trim") {
                    if (!args.HasMember("startFrame") || !args["startFrame"].IsInt() || !args.HasMember("endFrame") || !args["endFrame"].IsInt()) {
                        opSt = AnimationStatus::Error(AnimationError::InvalidDuration, "trim requires integer startFrame and endFrame");
                    } else {
                        opSt = TrimClip(clip, args["startFrame"].GetInt(), args["endFrame"].GetInt(), processed);
                        if (opSt) { clip.MoveContentsFrom(std::move(processed)); }
                    }
                } else if (op == "resample") {
                    float newRate = 0.f;
                    if (!args.HasMember("newFrameRate") || !TryReadFiniteFloat(args["newFrameRate"], newRate)) {
                        opSt = AnimationStatus::Error(AnimationError::InvalidDuration, "resample requires finite newFrameRate");
                    } else {
                        opSt = ResampleClip(clip, *skeleton, newRate, processed);
                        if (opSt) { clip.MoveContentsFrom(std::move(processed)); }
                    }
                } else if (op == "mirror") {
                    opSt = MirrorClip(clip, *skeleton, processed);
                    if (opSt) { clip.MoveContentsFrom(std::move(processed)); }
                } else if (op == "make_loopable") {
                    const uint32_t blend = (args.HasMember("blendFrames") && args["blendFrames"].IsUint()) ? args["blendFrames"].GetUint() : 3u;
                    opSt                 = MakeClipLoopable(clip, *skeleton, blend);
                } else if (op == "bake_additive") {
                    opSt = BakeAdditiveClip(clip, *skeleton, processed);
                    if (opSt) { clip.MoveContentsFrom(std::move(processed)); }
                } else {
                    opSt = AnimationStatus::Error(AnimationError::Unsupported, "unknown clip post-process op: " + std::string(op));
                }
                if (!opSt) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, opSt.message)));
                    return;
                }
            }
            for (const char *evKey : {"events", "upsertEvents"}) {
                if (args.HasMember(evKey) && args[evKey].IsArray()) {
                    std::string err;
                    if (!ApplyEventsArray(args[evKey], clip, err)) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, err)));
                        return;
                    }
                }
            }
            bool makeLoopable = false;
            ParseOptBool(args, "makeLoopable", false, makeLoopable);
            if (makeLoopable) {
                if (const auto ls = MakeClipLoopable(clip, *skeleton, 3); !ls) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, ls.message)));
                    return;
                }
            }
            if (args.HasMember("compression") && args["compression"].IsObject()) {
                const auto &c = args["compression"];
                if (c.HasMember("enabled") && c["enabled"].IsBool()) { aclHint.enabled = c["enabled"].GetBool(); }
                if (c.HasMember("errorThreshold") && (!TryReadFiniteFloat(c["errorThreshold"], aclHint.errorThreshold) || aclHint.errorThreshold <= 0.f)) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid compression.errorThreshold")));
                    return;
                }
                if (c.HasMember("level") && c["level"].IsUint()) {
                    aclHint.compressionLevel = static_cast<uint8_t>(std::min(4u, c["level"].GetUint()));
                }
            }

            std::string json;
            if (const auto s = WriteAnimJsonSource(clip, skelUuid, aclHint, json); !s) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, s.message)));
                return;
            }
            bool cook = true;
            ParseOptBool(args, "cook", true, cook);
            Uuid savedUuid;
            bool cookQueued = false;
            if (const auto st = SaveSourceAndQueueCook(savePath, ownerUuid, json, cook, savedUuid, cookQueued); !st) {
                done(McpToolResult::FromError(st));
                return;
            }

            LOG_I(AUDIT_TAG, "animation_clip path=%s uuid=%s frames=%u tracks=%zu", savePath.c_str(), savedUuid.ToString().c_str(),
                  clip.GetFrameCount(), clip.GetTracks().size());

            rapidjson::Document out(rapidjson::kObjectType);
            auto               &a = out.GetAllocator();
            AddStr(out, "assetUuid", savedUuid.ToString(), a);
            AddStr(out, "path", savePath, a);
            out.AddMember("frameRate", clip.GetFrameRate(), a);
            out.AddMember("frameCount", clip.GetFrameCount(), a);
            out.AddMember("duration", clip.GetDuration(), a);
            out.AddMember("trackCount", static_cast<uint64_t>(clip.GetTracks().size()), a);
            out.AddMember("eventCount", static_cast<uint64_t>(clip.GetEvents().size()), a);
            out.AddMember("cookQueued", cookQueued, a);
            done(McpToolResult::OkJson(ToJson(out)));
        }

        void ToolGraph(const McpToolInvocation &inv, sky::mcp::McpContinuation done)
        {
            rapidjson::Document args;
            if (!ParseObjectArgs(inv.argumentsJson, args)) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "arguments must be JSON object")));
                return;
            }
            const bool  isEdit = args.HasMember("assetUuid") || (!args.HasMember("template") && !args.HasMember("graph"));
            std::string savePath;
            Uuid        ownerUuid;
            GraphSource src;

            if (isEdit) {
                sky::editor::EditorAssetItem item;
                if (const auto st = ResolveCatalogAsset(args, item); !st) { done(McpToolResult::FromError(st)); return; }
                std::string existing;
                if (const auto st = ReadAssetSourceText(item.uuid, existing); !st) { done(McpToolResult::FromError(st)); return; }
                if (const auto pv = ParseGraphSource(existing, src, item.uuid); !pv) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, pv.diagnostics.front().message)));
                    return;
                }
                savePath  = item.path;
                ownerUuid = item.uuid;
                if (args.HasMember("replaceGraph") && args["replaceGraph"].IsObject()) {
                    rapidjson::StringBuffer                    buf;
                    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
                    args["replaceGraph"].Accept(w);
                    if (const auto pv = ParseGraphSource(std::string_view(buf.GetString(), buf.GetSize()), src, item.uuid); !pv) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, pv.diagnostics.front().message)));
                        return;
                    }
                }
                if (args.HasMember("setSkeleton") && args["setSkeleton"].IsString()) {
                    src.definition.skeleton = Uuid::CreateFromString(args["setSkeleton"].GetString());
                }
                if (args.HasMember("setLocomotionRootBone") && args["setLocomotionRootBone"].IsString()) {
                    src.definition.locomotionRootBone = args["setLocomotionRootBone"].GetString();
                }
            } else {
                if (!args.HasMember("path") || !args["path"].IsString()) {
                    done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "'path' (.graph) is required")));
                    return;
                }
                savePath = args["path"].GetString();
                if (!savePath.ends_with(".graph")) { savePath += ".graph"; }
                src.definition.version  = GRAPH_VERSION;
                src.definition.document = Uuid::Create();

                if (args.HasMember("graph") && args["graph"].IsObject()) {
                    rapidjson::StringBuffer                    buf;
                    rapidjson::Writer<rapidjson::StringBuffer> w(buf);
                    args["graph"].Accept(w);
                    if (const auto val = ParseGraphSource(std::string_view(buf.GetString(), buf.GetSize()), src, src.definition.document); !val) {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, val.diagnostics.front().message)));
                        return;
                    }
                } else if (args.HasMember("template") && args["template"].IsString()) {
                    const std::string_view tmpl = args["template"].GetString();
                    if (args.HasMember("skeletonUuid") && args["skeletonUuid"].IsString()) {
                        src.definition.skeleton = Uuid::CreateFromString(args["skeletonUuid"].GetString());
                    }
                    if (tmpl == "single_clip") {
                        const Uuid clipNodeId = Uuid::Create();
                        const Uuid outNodeId  = Uuid::Create();
                        GraphNode  cn;
                        cn.id   = clipNodeId;
                        cn.kind = GraphNodeKind::Clip;
                        cn.name = "Clip";
                        if (args.HasMember("clipUuid") && args["clipUuid"].IsString()) {
                            cn.clip = Uuid::CreateFromString(args["clipUuid"].GetString());
                        }
                        GraphNode on;
                        on.id                 = outNodeId;
                        on.kind               = GraphNodeKind::Output;
                        on.name               = "Output";
                        src.definition.nodes  = {cn, on};
                        src.definition.links  = {{Uuid::Create(), clipNodeId, GraphPin::Result, outNodeId, GraphPin::Pose}};
                        src.definition.output = outNodeId;
                        src.editor.nodes      = {{clipNodeId, 0.f, 0.f}, {outNodeId, 260.f, 0.f}};
                    } else if (tmpl == "locomotion_sm") {
                        const Uuid speedId   = Uuid::Create();
                        const Uuid smNodeId  = Uuid::Create();
                        const Uuid outNodeId = Uuid::Create();
                        const Uuid idleClip  = Uuid::Create();
                        const Uuid walkClip  = Uuid::Create();
                        const Uuid idleState = Uuid::Create();
                        const Uuid walkState = Uuid::Create();

                        src.definition.parameters.push_back({speedId, "Speed", GraphParameterType::Float, 0.f});
                        GraphNode nIdle;
                        nIdle.id   = idleClip;
                        nIdle.kind = GraphNodeKind::Clip;
                        nIdle.name = "IdleClip";
                        if (args.HasMember("idleClipUuid") && args["idleClipUuid"].IsString()) {
                            nIdle.clip = Uuid::CreateFromString(args["idleClipUuid"].GetString());
                        }
                        GraphNode nWalk;
                        nWalk.id   = walkClip;
                        nWalk.kind = GraphNodeKind::Clip;
                        nWalk.name = "WalkClip";
                        if (args.HasMember("walkClipUuid") && args["walkClipUuid"].IsString()) {
                            nWalk.clip = Uuid::CreateFromString(args["walkClipUuid"].GetString());
                        }
                        GraphNode nSm;
                        nSm.id         = smNodeId;
                        nSm.kind       = GraphNodeKind::StateMachine;
                        nSm.name       = "Locomotion";
                        nSm.entryState = idleState;
                        GraphNode nOut;
                        nOut.id   = outNodeId;
                        nOut.kind = GraphNodeKind::Output;
                        nOut.name = "Output";

                        src.definition.nodes  = {nIdle, nWalk, nSm, nOut};
                        src.definition.links  = {{Uuid::Create(), smNodeId, GraphPin::Result, outNodeId, GraphPin::Pose}};
                        src.definition.output = outNodeId;
                        src.definition.states = {{idleState, "Idle", smNodeId, idleClip}, {walkState, "Walk", smNodeId, walkClip}};

                        GraphTransition t1;
                        t1.id           = Uuid::Create();
                        t1.ownerMachine = smNodeId;
                        t1.from         = idleState;
                        t1.to           = walkState;
                        t1.duration     = 0.2f;
                        t1.blendMode    = GraphTransitionBlendMode::Inertialization;
                        t1.conditions   = {{speedId, GraphComparison::Greater, 0.1f}};

                        GraphTransition t2;
                        t2.id           = Uuid::Create();
                        t2.ownerMachine = smNodeId;
                        t2.from         = walkState;
                        t2.to           = idleState;
                        t2.duration     = 0.2f;
                        t2.blendMode    = GraphTransitionBlendMode::Inertialization;
                        t2.conditions   = {{speedId, GraphComparison::LessEqual, 0.1f}};

                        src.definition.transitions = {t1, t2};
                        src.editor.nodes = {{idleClip, 0.f, 0.f}, {walkClip, 0.f, 160.f}, {smNodeId, 280.f, 80.f}, {outNodeId, 560.f, 80.f}};
                    } else {
                        done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, "unknown graph template")));
                        return;
                    }
                }
            }

            CookedGraph cooked;
            const auto  compVal    = CompileGraphDefinition(src.definition, cooked);
            bool        allowDraft = false;
            ParseOptBool(args, "allowDraft", false, allowDraft);
            if (!compVal && !allowDraft) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, compVal.diagnostics.front().message)));
                return;
            }
            std::string json;
            if (const auto ws = WriteGraphSource(src, json, true); !ws) {
                done(McpToolResult::FromError(McpStatus::Error(McpErrorCode::INVALID_REQUEST, ws.diagnostics.front().message)));
                return;
            }
            bool cook = static_cast<bool>(compVal);
            ParseOptBool(args, "cook", cook, cook);
            Uuid savedUuid;
            bool cookQueued = false;
            if (const auto st = SaveSourceAndQueueCook(savePath, ownerUuid, json, cook, savedUuid, cookQueued); !st) {
                done(McpToolResult::FromError(st));
                return;
            }

            rapidjson::Document out(rapidjson::kObjectType);
            auto               &a = out.GetAllocator();
            AddStr(out, "assetUuid", savedUuid.ToString(), a);
            AddStr(out, "path", savePath, a);
            out.AddMember("executableValid", static_cast<bool>(compVal), a);
            out.AddMember("nodeCount", static_cast<uint64_t>(src.definition.nodes.size()), a);
            out.AddMember("stateCount", static_cast<uint64_t>(src.definition.states.size()), a);
            out.AddMember("cookQueued", cookQueued, a);
            done(McpToolResult::OkJson(ToJson(out)));
        }
    } // namespace

    bool RegisterAnimationMcpAssetSurface(McpRegistry &reg, std::string_view ownerId)
    {
        bool ok = true;

        ok &= reg.RegisterResource(ownerId,
                                   McpResourceDesc{"sky://animation/schema", false, "Animation Schema",
                                                   "Reflection schemas, Graph v3 node/parameter types, skinning solvers, clip presets, and limits",
                                                   "application/json", McpPermissionTier::READ_ONLY},
                                   HandleSchemaResource);
        ok &= reg.RegisterResource(ownerId,
                                   McpResourceDesc{"sky://animation/assets", false, "Animation Assets",
                                                   "Catalog listing of Skeleton, Skin, Clip (.anim), Graph, and SkinRig assets",
                                                   "application/json", McpPermissionTier::READ_ONLY},
                                   HandleAssetsResource);
        ok &= reg.RegisterResource(ownerId,
                                   McpResourceDesc{"sky://animation/skeleton/{assetUuid}", true, "Animation Skeleton",
                                                   "Detailed bone hierarchy, signatures, sockets, and humanoid map for a Skeleton asset",
                                                   "application/json", McpPermissionTier::READ_ONLY},
                                   HandleSkeletonResource);
        ok &= reg.RegisterResource(ownerId,
                                   McpResourceDesc{"sky://animation/clip/{assetUuid}", true, "Animation Clip",
                                                   "Metadata, tracks, curves, ACL status, and events for a Clip asset",
                                                   "application/json", McpPermissionTier::READ_ONLY},
                                   HandleClipResource);
        ok &= reg.RegisterResource(ownerId,
                                   McpResourceDesc{"sky://animation/graph/{assetUuid}", true, "Animation Graph",
                                                   "Canonical Graph v3 definition, compile diagnostics, and dependencies",
                                                   "application/json", McpPermissionTier::READ_ONLY},
                                   HandleGraphResource);

        ok &= reg.RegisterTool(
            ownerId,
            McpToolDesc{"animation_skeleton",
                        "Create a .skeleton asset (humanoid preset or explicit bones/sockets) or incrementally edit sockets preserving UUID and layoutSignature",
                        R"({"type":"object","properties":{"assetUuid":{"type":"string"},"path":{"type":"string"},"preset":{"type":"string","enum":["humanoid"]},"height":{"type":"number"},"includeDefaultSockets":{"type":"boolean"},"bones":{"type":"array"},"sockets":{"type":"array"},"extraSockets":{"type":"array"},"upsertSockets":{"type":"array"},"removeSockets":{"type":"array","items":{"type":"string"}},"humanoidMap":{"type":"object"},"cook":{"type":"boolean"}}})",
                        McpPermissionTier::EDITOR_SAFE, false, false, false, false, 10000},
            ToolSkeleton);

        ok &= reg.RegisterTool(
            ownerId,
            McpToolDesc{"animation_skin",
                        "Create or incrementally tune a declarative .skinrig AutoSkinning recipe (rigid_parts/bone_capsule/geodesic_voxel) preserving UUID",
                        R"({"type":"object","properties":{"assetUuid":{"type":"string"},"path":{"type":"string"},"sourceMesh":{"type":"string"},"skeleton":{"type":"string"},"inlineSkeleton":{"type":"object"},"solverMode":{"type":"string","enum":["rigid_parts","bone_capsule","geodesic_voxel"]},"defaultRadius":{"type":"number"},"falloffPower":{"type":"number"},"smoothingIterations":{"type":"integer"},"smoothingStrength":{"type":"number"},"mirrorX":{"type":"boolean"},"clearOverrides":{"type":"boolean"},"partBindings":{"type":"array"},"upsertPartBindings":{"type":"array"},"envelopes":{"type":"array"},"upsertEnvelopes":{"type":"array"},"overrides":{"type":"array"},"cook":{"type":"boolean"}}})",
                        McpPermissionTier::EDITOR_SAFE, false, false, false, false, 15000},
            ToolSkin);

        ok &= reg.RegisterTool(
            ownerId,
            McpToolDesc{"animation_clip_inspect",
                        "Sample an .anim clip at specific frames or times against its skeleton and inspect bone model positions and local Euler angles",
                        R"({"type":"object","properties":{"assetUuid":{"type":"string"},"path":{"type":"string"},"skeletonUuid":{"type":"string"},"frames":{"type":"array","items":{"type":"number"}},"times":{"type":"array","items":{"type":"number"}},"bones":{"type":"array","items":{"type":"string"}}}})",
                        McpPermissionTier::READ_ONLY, true, false, true, false, 10000},
            ToolClipInspect);

        ok &= reg.RegisterTool(
            ownerId,
            McpToolDesc{"animation_clip",
                        "Create (.anim via presets/poseKeys/fkEdits) or incrementally edit/post-process (trim/resample/mirror/make_loopable/bake_additive) an animation clip preserving UUID",
                        R"({"type":"object","properties":{"assetUuid":{"type":"string"},"path":{"type":"string"},"skeletonUuid":{"type":"string"},"name":{"type":"string"},"frameRate":{"type":"number"},"frameCount":{"type":"integer"},"preset":{"type":"string"},"amplitude":{"type":"number"},"poseKeys":{"type":"array"},"bakeDense":{"type":"boolean"},"fkEdits":{"type":"array"},"removeTracks":{"type":"array","items":{"type":"string"}},"events":{"type":"array"},"upsertEvents":{"type":"array"},"op":{"type":"string","enum":["trim","resample","mirror","make_loopable","bake_additive"]},"startFrame":{"type":"integer"},"endFrame":{"type":"integer"},"newFrameRate":{"type":"number"},"blendFrames":{"type":"integer"},"makeLoopable":{"type":"boolean"},"compression":{"type":"object"},"cook":{"type":"boolean"}}})",
                        McpPermissionTier::EDITOR_SAFE, false, false, false, false, 15000},
            ToolClip);

        ok &= reg.RegisterTool(
            ownerId,
            McpToolDesc{"animation_graph",
                        "Create (from single_clip/locomotion_sm template or Graph v3 JSON) or incrementally edit a .graph asset with compilation diagnostics",
                        R"({"type":"object","properties":{"assetUuid":{"type":"string"},"path":{"type":"string"},"template":{"type":"string","enum":["single_clip","locomotion_sm"]},"skeletonUuid":{"type":"string"},"clipUuid":{"type":"string"},"idleClipUuid":{"type":"string"},"walkClipUuid":{"type":"string"},"graph":{"type":"object"},"replaceGraph":{"type":"object"},"setSkeleton":{"type":"string"},"setLocomotionRootBone":{"type":"string"},"allowDraft":{"type":"boolean"},"cook":{"type":"boolean"}}})",
                        McpPermissionTier::EDITOR_SAFE, false, false, false, false, 10000},
            ToolGraph);

        return ok;
    }

} // namespace sky::animation::editor::mcp_internal
