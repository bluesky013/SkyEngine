#pragma once

#include <animation/assets/AnimationAsset.h>
#include <animation/assets/SkeletonAsset.h>
#include <core/logger/Logger.h>
#include <core/math/Vector3.h>
#include <core/util/Uuid.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/AssetCookService.h>
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/extension/EditorHostServices.h>
#include <editor/core/play/PlaySession.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/property/PropertyChangeNotifier.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <mcp/McpRegistry.h>
#include <mcp/McpStatus.h>
#include <mcp/McpTypes.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sky::animation::editor::mcp_internal {

    constexpr const char *AUDIT_TAG = "AnimationMcpAudit";

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

    inline std::string ToJson(const JsonValue &val)
    {
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        val.Accept(writer);
        return std::string(buf.GetString(), buf.GetSize());
    }

    inline void AddStr(JsonValue &obj, const char *key, std::string_view val, JsonAlloc &alloc)
    {
        JsonValue k(key ? key : "", alloc);
        JsonValue v(val.empty() ? "" : val.data(), static_cast<rapidjson::SizeType>(val.size()), alloc);
        obj.AddMember(k, v, alloc);
    }

    inline bool ParseObjectArgs(std::string_view json, rapidjson::Document &doc)
    {
        if (json.empty()) {
            doc.SetObject();
            return true;
        }
        doc.Parse(json.data(), json.size());
        return !doc.HasParseError() && doc.IsObject();
    }

    inline bool TryReadFiniteFloat(const JsonValue &val, float &out)
    {
        if (!val.IsNumber()) {
            return false;
        }
        const float f = static_cast<float>(val.GetDouble());
        if (!std::isfinite(f)) {
            return false;
        }
        out = f;
        return true;
    }

    inline bool TryParseVec3(const JsonValue &val, Vector3 &out)
    {
        if (!val.IsArray() || val.Size() != 3u) {
            return false;
        }
        float c[3]{};
        for (rapidjson::SizeType i = 0; i < 3u; ++i) {
            if (!TryReadFiniteFloat(val[i], c[i])) {
                return false;
            }
        }
        out = Vector3{c[0], c[1], c[2]};
        return true;
    }

    inline bool TryParseQuat(const JsonValue &val, Quaternion &out)
    {
        if (!val.IsArray() || val.Size() != 4u) {
            return false;
        }
        float c[4]{};
        for (rapidjson::SizeType i = 0; i < 4u; ++i) {
            if (!TryReadFiniteFloat(val[i], c[i])) {
                return false;
            }
        }
        Quaternion q(c[3], c[0], c[1], c[2]);
        if (q.Dot(q) <= 1e-8f) {
            return false;
        }
        q.Normalize();
        out = q;
        return true;
    }

    inline World *ResolveBoundEditableWorld(const Uuid &expectedRuntimeId)
    {
        auto *ctx   = sky::editor::EditorWorldContext::Get();
        auto *world = (ctx != nullptr && ctx->IsEditable()) ? ctx->GetWorld() : nullptr;
        if (world == nullptr || world->GetRuntimeId() != expectedRuntimeId) {
            return nullptr;
        }
        return world;
    }

    inline bool ParseOptBool(const JsonValue &obj, const char *key, bool def, bool &out)
    {
        out = def;
        if (!obj.HasMember(key)) {
            return true;
        }
        if (!obj[key].IsBool()) {
            return false;
        }
        out = obj[key].GetBool();
        return true;
    }

    inline std::string_view CookStateStr(sky::editor::AssetCookState s)
    {
        switch (s) {
        case sky::editor::AssetCookState::NotCooked: return "NotCooked";
        case sky::editor::AssetCookState::Cooking:   return "Cooking";
        case sky::editor::AssetCookState::Ready:     return "Ready";
        case sky::editor::AssetCookState::Failed:    return "Failed";
        default:                                     return "Unknown";
        }
    }

    inline sky::mcp::McpStatus ResolveCatalogAsset(const JsonValue &args, sky::editor::EditorAssetItem &outItem)
    {
        auto *catalog = sky::editor::EditorAssetCatalog::Get();
        if (catalog == nullptr) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::INTERNAL_ERROR, "EditorAssetCatalog unavailable");
        }
        if (args.HasMember("assetUuid") && args["assetUuid"].IsString() && args["assetUuid"].GetStringLength() > 0) {
            const Uuid id = Uuid::CreateFromString(args["assetUuid"].GetString());
            if (!id) {
                return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::INVALID_REQUEST, "invalid 'assetUuid'");
            }
            if (!catalog->Find(id, outItem)) {
                return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::NOT_FOUND, "asset not found in catalog");
            }
            return sky::mcp::McpStatus::Success();
        }
        if (args.HasMember("path") && args["path"].IsString() && args["path"].GetStringLength() > 0) {
            const std::string want = args["path"].GetString();
            if (catalog->FindByPath(want, outItem)) {
                return sky::mcp::McpStatus::Success();
            }
            for (const auto &it : catalog->Gather("")) {
                if (it.path == want) {
                    outItem = it;
                    return sky::mcp::McpStatus::Success();
                }
            }
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::NOT_FOUND, "asset path not found: " + want);
        }
        return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::INVALID_REQUEST, "specify 'assetUuid' or 'path'");
    }

    inline sky::mcp::McpStatus ReadAssetSourceText(const Uuid &uuid, std::string &outText)
    {
        auto *db = AssetDataBase::Get();
        if (db == nullptr) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::INTERNAL_ERROR, "AssetDataBase unavailable");
        }
        const auto src = db->FindAsset(uuid);
        if (!src) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::NOT_FOUND, "asset source not found in AssetDataBase");
        }
        const auto file = db->OpenFile(src->path);
        if (!file || !file->ReadString(outText)) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::INTERNAL_ERROR, "failed to read asset source text");
        }
        return sky::mcp::McpStatus::Success();
    }

    inline sky::mcp::McpStatus SaveSourceAndQueueCook(std::string_view displayPath,
                                                      const Uuid      &expectedOwner,
                                                      std::string_view content,
                                                      bool             cookFlag,
                                                      Uuid            &outSavedUuid,
                                                      bool            &outCookQueued)
    {
        outCookQueued = false;
        auto *mutSvc  = sky::editor::AssetMutationService::Get();
        if (mutSvc == nullptr) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::INTERNAL_ERROR, "AssetMutationService unavailable");
        }
        const auto st = mutSvc->SaveGeneratedSource(std::string(displayPath), expectedOwner, content, outSavedUuid);
        if (!static_cast<bool>(st) || !outSavedUuid || (expectedOwner && outSavedUuid != expectedOwner)) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::CONFLICT_STATE,
                                              st.message.empty() ? "failed to save generated animation source" : st.message);
        }
        if (cookFlag) {
            if (auto *cookSvc = sky::editor::AssetCookService::Get(); cookSvc != nullptr) {
                cookSvc->RequestCook(outSavedUuid);
                outCookQueued = true;
            }
        }
        return sky::mcp::McpStatus::Success();
    }

    inline sky::mcp::McpStatus LoadSkeletonForAuthoring(const Uuid &skeletonUuid, SkeletonPtr &outSkeleton, SkeletonData *outData = nullptr)
    {
        if (!skeletonUuid) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::INVALID_REQUEST, "skeletonUuid is required");
        }
        std::string text;
        if (ReadAssetSourceText(skeletonUuid, text)) {
            SkeletonData data;
            if (const auto s = ParseSkeletonSource(text, data); s) {
                AnimationStatus bs;
                outSkeleton = Skeleton::BuildSkeleton(data, &bs);
                if (outSkeleton) {
                    if (outData != nullptr) {
                        *outData = std::move(data);
                    }
                    return sky::mcp::McpStatus::Success();
                }
                return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::INVALID_REQUEST, bs.message);
            }
        }
        if (auto *mgr = AssetManager::Get()) {
            if (auto asset = mgr->LoadAsset<Skeleton>(skeletonUuid, AssetLoadPolicy::ProductsOnly)) {
                asset->BlockUntilLoaded();
                if (asset->IsLoaded() && asset->Data().IsLoadValid()) {
                    AnimationStatus bs;
                    outSkeleton = FetchOrCreateSkeletonByAsset(asset, &bs);
                    if (outSkeleton) {
                        if (outData != nullptr) {
                            *outData = asset->Data();
                        }
                        return sky::mcp::McpStatus::Success();
                    }
                }
            }
        }
        return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::NOT_FOUND, "skeleton asset could not be loaded: " + skeletonUuid.ToString());
    }

    struct EditableSceneContext {
        sky::editor::EditorHostServices services;
        sky::editor::SceneDocument     *document = nullptr;
        World                          *world    = nullptr;

        bool UsesSceneDocument() const noexcept
        {
            return document != nullptr;
        }
        World *CurrentWorld() const noexcept
        {
            if (document != nullptr) {
                return document->GetWorld();
            }
            return world;
        }
    };

    inline sky::mcp::McpStatus RequireEditableScene(EditableSceneContext &ctx)
    {
        if (auto *reg = sky::editor::EditorHostServiceRegistry::Get()) {
            ctx.services = reg->GetServices();
        }
        if (ctx.services.playSession != nullptr && ctx.services.playSession->GetState() != sky::editor::PlayState::Editing) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::CONFLICT_STATE,
                                              "cannot mutate edit scene while Play-In-Editor is active");
        }
        if (ctx.services.getSceneDocument) {
            ctx.document = ctx.services.getSceneDocument();
        }
        if (ctx.document != nullptr) {
            if (ctx.document->IsReadOnly()) {
                return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::CONFLICT_STATE,
                                                  ctx.document->GetReadOnlyReason().empty() ? "scene document is read-only"
                                                                                            : ctx.document->GetReadOnlyReason());
            }
            ctx.world = ctx.document->GetWorld();
            return ctx.world ? sky::mcp::McpStatus::Success()
                             : sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::CONFLICT_STATE, "scene document has no active world");
        }
        auto *ewc = sky::editor::EditorWorldContext::Get();
        if (ewc == nullptr || !ewc->IsEditable() || ewc->GetWorld() == nullptr) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::CONFLICT_STATE, "no editable world available");
        }
        ctx.world = ewc->GetWorld();
        return sky::mcp::McpStatus::Success();
    }

    inline World *ResolveActiveOrPieWorld()
    {
        if (auto *reg = sky::editor::EditorHostServiceRegistry::Get()) {
            const auto svc = reg->GetServices();
            if (svc.playSession != nullptr && svc.playSession->GetState() != sky::editor::PlayState::Editing &&
                svc.playSession->GetWorld() != nullptr) {
                return svc.playSession->GetWorld().Get();
            }
            if (svc.getSceneDocument) {
                if (auto *doc = svc.getSceneDocument(); doc != nullptr && doc->GetWorld() != nullptr) {
                    return doc->GetWorld();
                }
            }
        }
        if (auto *ewc = sky::editor::EditorWorldContext::Get()) {
            return ewc->GetWorld();
        }
        return nullptr;
    }

    class PreExecutedBatchCommand final : public sky::editor::UndoCommand {
    public:
        PreExecutedBatchCommand(std::string label, std::vector<sky::editor::UndoCommandPtr> inSteps)
            : UndoCommand(std::move(label)), steps(std::move(inSteps))
        {
        }
        void Do() override
        {
            if (firstDo) {
                firstDo = false;
                return;
            }
            for (auto &s : steps) {
                if (s) {
                    s->Do();
                }
            }
        }
        void Undo() override
        {
            for (auto it = steps.rbegin(); it != steps.rend(); ++it) {
                if (*it) {
                    (*it)->Undo();
                }
            }
        }

    private:
        std::vector<sky::editor::UndoCommandPtr> steps;
        bool                                     firstDo = true;
    };

    inline void RollbackCommands(std::vector<sky::editor::UndoCommandPtr> &executed)
    {
        for (auto it = executed.rbegin(); it != executed.rend(); ++it) {
            if (*it) {
                (*it)->Undo();
            }
        }
        executed.clear();
    }

    inline sky::mcp::McpStatus RunAndPush(sky::editor::UndoCommandPtr               cmd,
                                          std::vector<sky::editor::UndoCommandPtr> &executed,
                                          std::string_view                          errMsg)
    {
        if (!cmd) {
            return sky::mcp::McpStatus::Error(sky::mcp::McpErrorCode::CONFLICT_STATE, std::string(errMsg));
        }
        cmd->Do();
        executed.push_back(std::move(cmd));
        return sky::mcp::McpStatus::Success();
    }

    // Register asset-side Resources (5) and Tools (5) defined in AnimationMcpAssetTools.cpp.
    bool RegisterAnimationMcpAssetSurface(sky::mcp::McpRegistry &reg, std::string_view ownerId);

} // namespace sky::animation::editor::mcp_internal
