#include <usd/editor/UsdSceneDocument.h>

#include <core/file/FileSystem.h>
#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <content/assets/WorldAsset.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <usd/UsdComponentAdapter.h>
#include <usd/UsdReflectionBridge.h>
#include <usd/UsdSceneStage.h>
#include <usd/UsdWorldCompiler.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <unordered_map>

namespace sky::usd {
    namespace {
        namespace fs = std::filesystem;

        class LambdaUndoCommand final : public editor::UndoCommand {
        public:
            LambdaUndoCommand(std::weak_ptr<void> lifetime, std::function<bool()> doFn, std::function<bool()> undoFn)
                : lifetime(std::move(lifetime)), doFn(std::move(doFn)), undoFn(std::move(undoFn))
            {
            }
            editor::CommandExecutionMode GetExecutionMode() const override
            {
                return editor::CommandExecutionMode::HOST_SAFE_TICK;
            }
            void Do() override
            {
                TryDo();
            }
            void Undo() override
            {
                TryUndo();
            }
            bool TryDo() override
            {
                return !lifetime.expired() && doFn && doFn();
            }
            bool TryUndo() override
            {
                return !lifetime.expired() && undoFn && undoFn();
            }

        private:
            std::weak_ptr<void>   lifetime;
            std::function<bool()> doFn;
            std::function<bool()> undoFn;
        };

        bool WriteFileAtomic(const fs::path &target, std::string_view content, std::string &error)
        {
            const fs::path  parentDir = target.parent_path().empty() ? fs::current_path() : target.parent_path();
            std::error_code ec;
            fs::create_directories(parentDir, ec);
            if (ec) {
                error = ec.message();
                return false;
            }
            const NativeFileSystem         parentFs(FilePath(parentDir.string()));
            const FilePath                 fileName(target.filename().string());
            const FilePath                 tempName(target.filename().string() + ".sky-tmp-" + Uuid::Create().ToString());
            const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t *>(content.data()), content.size());
            if (const auto written = parentFs.WriteFileExclusive(tempName, bytes); !written) {
                error = written.message;
                return false;
            }
            if (const auto flushed = parentFs.FlushFile(tempName); !flushed && flushed.error != FileOperationError::Unsupported) {
                parentFs.RemoveFile(tempName);
                error = flushed.message;
                return false;
            }
            if (const auto replaced = parentFs.ReplaceFileAtomic(tempName, fileName); !replaced) {
                parentFs.RemoveFile(tempName);
                error = replaced.message;
                return false;
            }
            return true;
        }

        bool IsFiniteNonZeroScaleTransform(const Transform &t)
        {
            const float values[] = {t.translation.x, t.translation.y, t.translation.z, t.rotation.w, t.rotation.x,
                                    t.rotation.y,    t.rotation.z,    t.scale.x,       t.scale.y,    t.scale.z};
            for (const float v : values) {
                if (!std::isfinite(v))
                    return false;
            }
            return t.scale.x != 0.0F && t.scale.y != 0.0F && t.scale.z != 0.0F;
        }

        class PreparedUsdScene final : public editor::PreparedSceneDocument {
        public:
            PreparedUsdScene(std::vector<std::string> report, std::string assemblyRootUsda, std::string baseRelPath, std::string baseLayerUsda)
                : PreparedSceneDocument(std::move(report), std::move(assemblyRootUsda))
                , baseRelPath(std::move(baseRelPath))
                , baseLayerUsda(std::move(baseLayerUsda))
            {
            }
            bool Commit(const editor::SceneDocumentOpenContext &context, std::shared_ptr<editor::SceneDocument> &out, std::string &error) override
            {
                if (!baseRelPath.empty()) {
                    const fs::path baseFull = fs::path(context.path).parent_path() / baseRelPath;
                    if (!WriteFileAtomic(baseFull, baseLayerUsda, error))
                        return false;
                }
                const auto doc = std::make_shared<UsdSceneDocument>(context);
                if (!doc->Load()) {
                    error = doc->GetLastError();
                    return false;
                }
                out = doc;
                return true;
            }

        private:
            std::string baseRelPath;
            std::string baseLayerUsda;
        };

        const char *TransformOpName(editor::SceneTransformOperation op)
        {
            switch (op) {
            case editor::SceneTransformOperation::TRANSLATE: return "xformOp:translate";
            case editor::SceneTransformOperation::ROTATE: return "xformOp:orient";
            case editor::SceneTransformOperation::SCALE: return "xformOp:scale";
            default: return "";
            }
        }

        std::string BuildAssemblyRootUsda(const std::string &baseRelPath)
        {
            return "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    subLayers = [\n        @" + baseRelPath +
                   "@\n    ]\n    upAxis = \"Y\"\n)\n";
        }
    } // namespace

    struct UsdSceneDocument::Impl {
        editor::SceneDocumentOpenContext      context;
        std::unique_ptr<UsdSceneStage>        stage;
        WorldPtr                              world;
        std::unordered_map<Uuid, std::string> uuidToPath;
        std::unordered_map<std::string, Any>  configCache;
        std::string                           lastError;
        uint64_t                              editRevision         = 0;
        uint64_t                              projectionGeneration = 0;
        uint64_t                              configRevision       = 0;

        bool      previewActive = false;
        Uuid      previewEntity;
        Transform previewBefore;
        Transform previewLast;

        bool Fail(std::string msg)
        {
            lastError = std::move(msg);
            return false;
        }

        bool Check(const Status &status)
        {
            return status ? true : Fail(status.message);
        }

        void RefreshIndex()
        {
            uuidToPath.clear();
            if (!stage)
                return;
            for (const auto &prim : stage->CollectPrims()) {
                if (prim.uuid)
                    uuidToPath.emplace(prim.uuid, prim.path);
            }
        }

        bool RebuildWorldProjection()
        {
            if (!stage)
                return Fail("USD stage is not open");
            WorldAssetData cooked;
            std::string    error;
            if (!CompileUsdStageToWorld(*stage, cooked, error))
                return Fail(std::move(error));
            WorldPtr nextWorld;
            if (!InstantiateWorldAsset(cooked, nextWorld, error))
                return Fail(std::move(error));
            world = std::move(nextWorld);
            RefreshIndex();
            configCache.clear();
            ++projectionGeneration;
            return true;
        }

        std::string PathFor(const Uuid &entity) const
        {
            const auto it = uuidToPath.find(entity);
            return it == uuidToPath.end() ? std::string{} : it->second;
        }

        void SyncWorldTransform(const Uuid &entity, const Transform &local)
        {
            if (auto *actor = world ? world->GetActorByUuid(entity) : nullptr) {
                if (auto *tr = actor->GetComponent<TransformComponent>())
                    tr->SetLocalTransform(local);
            }
        }

        void SyncComposedTransform(const Uuid &entity, const std::string &primPath)
        {
            UsdTransformData composed;
            if (stage->ReadTransform(primPath, composed))
                SyncWorldTransform(entity, composed.local);
        }

        bool RestoreAttribute(const std::string &primPath, const std::string &attrName, const UsdAttributeInfo &prev)
        {
            if (prev.authoredInEditLayer)
                return Check(stage->SetAttribute(primPath, attrName, prev.value));
            return Check(stage->ClearAttribute(primPath, attrName));
        }

        bool HasOpinion(const std::string &primPath, const std::string &attrName) const
        {
            UsdAttributeInfo info;
            return (stage->ReadAttribute(primPath, attrName, info) && info.authoredInEditLayer) ||
                   stage->HasAttributeAuthoredWithPrefix(primPath, attrName + ":");
        }

        bool ClearOpinionAttr(const std::string &primPath, const std::string &attrName)
        {
            return Check(stage->ClearAttribute(primPath, attrName)) &&
                   Check(stage->ClearAttributesWithPrefix(primPath, attrName + ":"));
        }

        bool RestoreTransformOp(const std::string &primPath, const char *opName, const UsdAttributeInfo &prev)
        {
            if (prev.authoredInEditLayer)
                return Check(stage->SetAttribute(primPath, opName, prev.value));
            return Check(stage->ClearTransformOp(primPath, opName));
        }

        bool SyncAfterPropertyChange(const Uuid &entity, const std::string &category, const std::string &primPath)
        {
            if (category == "TransformComponent") {
                SyncComposedTransform(entity, primPath);
            }
            return true;
        }

        bool CommitLayerEdit(UsdSceneDocument            &owner,
                             const std::string           &targetLayer,
                             const std::function<bool()> &edit,
                             bool                         rebuildProjection,
                             bool                         bumpConfig = false)
        {
            if (!stage)
                return Fail("USD stage is not open");
            ScopedEditLayer scope(*stage, targetLayer);
            if (!scope)
                return Fail("Target edit layer is no longer loaded");
            // Snapshot the active edit layer before projection-rebuilding edits so validation failure rolls back cleanly.
            std::string layerBackup;
            const bool  capturedBackup = rebuildProjection && static_cast<bool>(stage->ExportEditLayerText(layerBackup));
            const auto  rollback       = [&]() {
                if (capturedBackup) {
                    stage->RestoreEditLayerText(layerBackup);
                }
            };
            if (!edit()) {
                rollback();
                return false;
            }
            if (rebuildProjection && !RebuildWorldProjection()) {
                rollback();
                return false;
            }
            previewActive = false;
            if (bumpConfig)
                ++configRevision;
            ++editRevision;
            owner.MarkDirty();
            return true;
        }
    };

    UsdSceneDocument::UsdSceneDocument(const editor::SceneDocumentOpenContext &context)
        : SceneDocument(context.path), impl(std::make_unique<Impl>())
    {
        impl->context = context;
        UsdComponentAdapterRegistry::Get()->EnsureBuiltinAdapters();
    }

    UsdSceneDocument::~UsdSceneDocument()
    {
        InvalidateEditLifetime();
    }

    bool UsdSceneDocument::IsSdkReady()
    {
        return static_cast<bool>(CheckSdkReady());
    }

    std::shared_ptr<editor::PreparedSceneDocument>
    UsdSceneDocument::Prepare(const editor::SceneDocumentCreateRequest &request, std::vector<std::string> &report, std::string &error)
    {
        UsdComponentAdapterRegistry::Get()->EnsureBuiltinAdapters();
        std::unique_ptr<UsdSceneStage> stage;
        if (const auto status = UsdSceneStage::CreateInMemory("base.usda", stage); !status) {
            error = status.message;
            return {};
        }
        if (request.legacy) {
            if (!ImportLegacyWorldJsonToUsd(request.legacy->sourceBytes, *stage, error))
                return {};
            report.push_back("Imported legacy World into layered OpenUSD (.usda)");
        }
        if (const auto status = stage->MarkAsSubLayer(); !status) {
            error = status.message;
            return {};
        }
        std::string baseText;
        if (const auto status = stage->ExportToString(baseText); !status) {
            error = status.message;
            return {};
        }
        const std::string stem        = UsdSceneStage::SanitizePrimName(fs::path(request.path).stem().string());
        const std::string baseRelPath = "layers/" + stem + "/base.usda";
        return std::make_shared<PreparedUsdScene>(std::move(report), BuildAssemblyRootUsda(baseRelPath), baseRelPath, std::move(baseText));
    }

    bool UsdSceneDocument::Load()
    {
        std::unique_ptr<UsdSceneStage> opened;
        if (!impl->Check(UsdSceneStage::Open(impl->context.path, opened)))
            return false;

        // Never mutate external USD files on Load; prims without sky:uuid receive deterministic SHA-256 UUIDs.
        impl->stage = std::move(opened);
        if (!impl->RebuildWorldProjection()) {
            impl->stage.reset();
            return false;
        }
        ++impl->editRevision;
        ClearDirty();
        return true;
    }

    bool UsdSceneDocument::Save()
    {
        if (!impl->stage)
            return impl->Fail("USD stage is not open");
        if (!impl->Check(impl->stage->Save()))
            return false;
        ClearDirty();
        return true;
    }

    bool UsdSceneDocument::SaveActiveLayer()
    {
        if (!impl->stage)
            return impl->Fail("USD stage is not open");
        if (!impl->Check(impl->stage->SaveEditLayer()))
            return false;
        if (!impl->stage->IsDirty())
            ClearDirty();
        return true;
    }

    bool UsdSceneDocument::IsReadOnly() const
    {
        return !impl->stage;
    }

    std::string UsdSceneDocument::GetReadOnlyReason() const
    {
        return impl->stage ? std::string{} : "USD scene is not open";
    }

    std::vector<std::string> UsdSceneDocument::GetLayerPaths() const
    {
        return impl->stage ? impl->stage->GetLocalLayerPaths() : std::vector<std::string>{};
    }

    std::string UsdSceneDocument::GetActiveEditLayer() const
    {
        return impl->stage ? impl->stage->GetEditTargetLayerPath() : std::string{};
    }

    bool UsdSceneDocument::SetActiveEditLayer(const std::string &layerPath)
    {
        if (!impl->stage)
            return impl->Fail("USD stage is not open");
        return impl->Check(impl->stage->SetEditTargetLayer(layerPath));
    }

    bool UsdSceneDocument::AddSubLayer(const std::string &relativePath)
    {
        if (!impl->stage)
            return impl->Fail("USD stage is not open");
        if (!impl->Check(impl->stage->AddSubLayer(relativePath, true)))
            return false;
        MarkDirty();
        return true;
    }

    bool UsdSceneDocument::ReloadExternalChanges()
    {
        if (!impl->stage)
            return impl->Fail("USD stage is not open");
        UsdReloadResult reload;
        if (!impl->Check(impl->stage->ReloadExternalChanges(reload)))
            return false;
        if (reload.changed) {
            if (!impl->RebuildWorldProjection())
                return false;
            ++impl->editRevision;
            ++impl->configRevision;
        }
        if (!reload.skippedDirtyLayers.empty()) {
            return impl->Fail("Skipped reloading dirty layer(s) with unsaved local edits: " + reload.skippedDirtyLayers.front());
        }
        impl->lastError.clear();
        return true;
    }

    World *UsdSceneDocument::GetWorld() const
    {
        return impl->world.Get();
    }

    WorldPtr UsdSceneDocument::CreatePlayWorld()
    {
        if (!impl->world) {
            impl->Fail("USD scene is not loaded");
            return {};
        }
        WorldAssetData captured;
        std::string    error;
        if (!CaptureWorldAsset(*impl->world, captured, error)) {
            impl->Fail(std::move(error));
            return {};
        }
        WorldPtr playWorld;
        if (!InstantiateWorldAsset(captured, playWorld, error)) {
            impl->Fail(std::move(error));
            return {};
        }
        return playWorld;
    }

    const std::string &UsdSceneDocument::GetLastError() const
    {
        return impl->lastError;
    }

    editor::IEditorPropertySource *UsdSceneDocument::GetPropertySource()
    {
        return this;
    }

    bool UsdSceneDocument::AllowsStructuralEditing() const
    {
        return impl->stage != nullptr;
    }

    bool UsdSceneDocument::AllowsWorldConfiguration() const
    {
        return impl->stage != nullptr;
    }

    bool UsdSceneDocument::SupportsStructureCommands() const
    {
        return impl->stage != nullptr;
    }

    uint64_t UsdSceneDocument::GetEditRevision() const
    {
        return impl->editRevision;
    }

    uint64_t UsdSceneDocument::GetProjectionGeneration() const
    {
        return impl->projectionGeneration;
    }

    bool UsdSceneDocument::ReadTransform(const Uuid &entity, editor::SceneTransformState &out) const
    {
        return SceneDocument::ReadTransform(entity, out);
    }

    bool UsdSceneDocument::CanEditTransform(const Uuid &entity, editor::SceneTransformOperation operation) const
    {
        return impl->stage != nullptr && operation < editor::SceneTransformOperation::END && !impl->PathFor(entity).empty();
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeTransformCommand(const editor::SceneTransformState &expected, const Transform &after)
    {
        const std::string path = impl->PathFor(expected.entity);
        if (path.empty() || expected.revision != impl->editRevision)
            return {};
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const Uuid        entity      = expected.entity;

        // Capture prior edit-layer TRS opinions so Undo restores exact sparse sublayer state instead of stamping overrides.
        UsdAttributeInfo prevT;
        UsdAttributeInfo prevR;
        UsdAttributeInfo prevS;
        impl->stage->ReadAttribute(path, "xformOp:translate", prevT);
        impl->stage->ReadAttribute(path, "xformOp:orient", prevR);
        impl->stage->ReadAttribute(path, "xformOp:scale", prevS);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, entity, after, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string p = impl->PathFor(entity);
                        if (p.empty() || !impl->Check(impl->stage->SetTransform(p, after)))
                            return false;
                        impl->SyncWorldTransform(entity, after);
                        return true;
                    },
                    false);
            },
            [this, entity, targetLayer, prevT, prevR, prevS]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string p = impl->PathFor(entity);
                        if (p.empty())
                            return false;
                        if (!impl->RestoreTransformOp(p, "xformOp:translate", prevT) ||
                            !impl->RestoreTransformOp(p, "xformOp:orient", prevR) ||
                            !impl->RestoreTransformOp(p, "xformOp:scale", prevS)) {
                            return false;
                        }
                        impl->SyncComposedTransform(entity, p);
                        return true;
                    },
                    false);
            });
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeClearTransformCommand(const editor::SceneTransformState &expected)
    {
        return MakeClearTransformCommand(expected, editor::SceneTransformOperation::TRANSLATE);
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeClearTransformCommand(const editor::SceneTransformState &expected,
                                                                       editor::SceneTransformOperation    operation)
    {
        if (operation >= editor::SceneTransformOperation::END)
            return {};
        const std::string path = impl->PathFor(expected.entity);
        if (path.empty() || expected.revision != impl->editRevision)
            return {};
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const char       *opName      = TransformOpName(operation);
        UsdAttributeInfo  prevAttr;
        impl->stage->ReadAttribute(path, opName, prevAttr);
        const Uuid entity = expected.entity;

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, entity, opName, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string p = impl->PathFor(entity);
                        if (p.empty() || !impl->Check(impl->stage->ClearTransformOp(p, opName)))
                            return false;
                        impl->SyncComposedTransform(entity, p);
                        return true;
                    },
                    false);
            },
            [this, entity, opName, targetLayer, prevAttr]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string p = impl->PathFor(entity);
                        if (p.empty() || !impl->RestoreTransformOp(p, opName, prevAttr))
                            return false;
                        impl->SyncComposedTransform(entity, p);
                        return true;
                    },
                    false);
            });
    }

    bool UsdSceneDocument::PreviewTransform(const editor::SceneTransformState &expected, const Transform &value)
    {
        if (!impl->world || expected.revision != impl->editRevision)
            return false;
        auto *actor = impl->world->GetActorByUuid(expected.entity);
        auto *tr    = actor ? actor->GetComponent<TransformComponent>() : nullptr;
        if (!tr)
            return false;
        if (!impl->previewActive) {
            impl->previewActive = true;
            impl->previewEntity = expected.entity;
            impl->previewBefore = tr->GetLocalTransform();
        }
        impl->previewLast = value;
        tr->SetLocalTransform(value);
        return true;
    }

    bool UsdSceneDocument::IsTransformPreviewCurrent(const editor::SceneTransformState &expected, const Transform &lastRequested) const
    {
        return impl->previewActive && impl->previewEntity == expected.entity && expected.revision == impl->editRevision &&
               editor::SameSceneTransform(impl->previewLast, lastRequested);
    }

    bool UsdSceneDocument::CancelTransformPreview(const editor::SceneTransformState &expected, const Transform &)
    {
        if (!impl->previewActive || impl->previewEntity != expected.entity || expected.revision != impl->editRevision)
            return false;
        impl->SyncWorldTransform(expected.entity, impl->previewBefore);
        impl->previewActive = false;
        return true;
    }

    std::vector<editor::SceneCreationType> UsdSceneDocument::GetCreationTypes() const
    {
        return {
            {"Xform", "Empty Actor", "Basic", 0},
            {"Camera", "Camera", "Basic", 1},
            {"DistantLight", "Directional Light", "Lights", 2},
        };
    }

    bool UsdSceneDocument::CanStructure(const editor::SceneStructureRequest &request) const
    {
        if (!impl->stage || request.operation >= editor::SceneStructureOperation::END)
            return false;
        if (request.operation == editor::SceneStructureOperation::CREATE) {
            return !request.parent || !impl->PathFor(request.parent).empty();
        }
        const std::string entityPath = impl->PathFor(request.expected.entity);
        if (entityPath.empty())
            return false;
        if (request.operation == editor::SceneStructureOperation::RENAME)
            return !request.name.empty();
        if (request.operation == editor::SceneStructureOperation::REPARENT) {
            if (impl->stage->HasPrimInWeakerLayers(entityPath))
                return false;
            if (request.parent) {
                const std::string parentPath = impl->PathFor(request.parent);
                if (parentPath.empty() || parentPath == entityPath ||
                    (parentPath.size() > entityPath.size() && parentPath.compare(0, entityPath.size(), entityPath) == 0 &&
                     parentPath[entityPath.size()] == '/')) {
                    return false;
                }
            }
        }
        return true;
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeStructureCommand(const editor::SceneStructureRequest &request)
    {
        if (!CanStructure(request))
            return {};
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();

        switch (request.operation) {
        case editor::SceneStructureOperation::CREATE: {
            const Uuid        newId      = request.createdEntity ? request.createdEntity : Uuid::Create();
            const std::string parentPath = request.parent ? impl->PathFor(request.parent) : std::string{};
            const std::string name       = request.name.empty() ? "Actor" : request.name;
            const std::string typeName   = request.creatorId.empty() ? "Xform" : request.creatorId;
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, newId, parentPath, name, typeName, targetLayer]() {
                    return impl->CommitLayerEdit(
                        *this, targetLayer,
                        [&]() {
                            std::string createdPath;
                            return impl->Check(impl->stage->CreatePrim(parentPath, name, typeName, newId, createdPath));
                        },
                        true);
                },
                [this, newId, targetLayer]() {
                    return impl->CommitLayerEdit(
                        *this, targetLayer,
                        [&]() {
                            const std::string path = impl->PathFor(newId);
                            return !path.empty() && impl->Check(impl->stage->RemovePrim(path));
                        },
                        true);
                });
        }
        case editor::SceneStructureOperation::RENAME: {
            const Uuid        entity  = request.expected.entity;
            const std::string newName = request.name;
            const auto       *actor   = impl->world ? impl->world->GetActorByUuid(entity) : nullptr;
            std::string       oldName = actor ? actor->GetName() : std::string{};
            if (oldName.empty()) {
                UsdPrimInfo info;
                if (impl->stage->ReadPrim(impl->PathFor(entity), info))
                    oldName = info.name;
            }
            if (oldName.empty() || newName.empty())
                return {};
            const auto        renameTo = [this, entity, targetLayer](const std::string &targetName) {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string path = impl->PathFor(entity);
                        std::string       outPath;
                        if (path.empty() || !impl->Check(impl->stage->RenamePrim(path, targetName, outPath)))
                            return false;
                        impl->RefreshIndex();
                        if (auto *a = impl->world ? impl->world->GetActorByUuid(entity) : nullptr)
                            a->SetName(targetName);
                        return true;
                    },
                    false);
            };
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(), [renameTo, newName]() { return renameTo(newName); }, [renameTo, oldName]() { return renameTo(oldName); });
        }
        case editor::SceneStructureOperation::REPARENT: {
            const Uuid        entity    = request.expected.entity;
            const Uuid        newParent = request.parent;
            const Uuid        oldParent = request.expected.parent;
            const std::string path      = impl->PathFor(entity);
            UsdTransformData  beforeTr;
            Transform         beforeWorld    = Transform::GetIdentity();
            Transform         newParentWorld = Transform::GetIdentity();
            if (!impl->stage->ReadTransform(path, beforeTr) || !impl->stage->ReadWorldTransform(path, beforeWorld))
                return {};
            if (newParent) {
                const std::string newParentPath = impl->PathFor(newParent);
                if (newParentPath.empty() || !impl->stage->ReadWorldTransform(newParentPath, newParentWorld))
                    return {};
            }
            const Transform preservedLocal = newParentWorld.GetInverse() * beforeWorld;
            const Transform originalLocal  = beforeTr.local;
            if (!IsFiniteNonZeroScaleTransform(preservedLocal) || !IsFiniteNonZeroScaleTransform(originalLocal)) {
                impl->Fail("Cannot reparent actor because its preserved local transform is non-finite or singular");
                return {};
            }
            const auto      reparentTo     = [this, entity, targetLayer](const Uuid &parentId, const Transform &localTr) {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string p      = impl->PathFor(entity);
                        const std::string parent = parentId ? impl->PathFor(parentId) : std::string{};
                        std::string       outPath;
                        return impl->Check(impl->stage->ReparentPrim(p, parent, outPath)) &&
                               impl->Check(impl->stage->SetTransform(outPath, localTr));
                    },
                    true);
            };
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [reparentTo, newParent, preservedLocal]() { return reparentTo(newParent, preservedLocal); },
                [reparentTo, oldParent, originalLocal]() { return reparentTo(oldParent, originalLocal); });
        }
        case editor::SceneStructureOperation::DELETE_SUBTREE: {
            struct DeleteSnapshot {
                std::string primPath;
                std::string specUsda;
                bool        hadSpec = false;
            };
            const auto snapshot = std::make_shared<DeleteSnapshot>();
            snapshot->primPath  = impl->PathFor(request.expected.entity);
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, snapshot, targetLayer]() {
                    return impl->CommitLayerEdit(
                        *this, targetLayer,
                        [&]() {
                            return impl->Check(impl->stage->ExportEditLayerPrimSpec(snapshot->primPath, snapshot->specUsda, snapshot->hadSpec)) &&
                                   impl->Check(impl->stage->RemovePrim(snapshot->primPath));
                        },
                        true);
                },
                [this, snapshot, targetLayer]() {
                    return impl->CommitLayerEdit(
                        *this, targetLayer,
                        [&]() {
                            if (snapshot->hadSpec)
                                return impl->Check(impl->stage->RestoreEditLayerPrimSpec(snapshot->primPath, snapshot->specUsda));
                            return impl->Check(impl->stage->ClearPrimActive(snapshot->primPath));
                        },
                        true);
                });
        }
        case editor::SceneStructureOperation::DUPLICATE_SUBTREE: {
            const Uuid entity      = request.expected.entity;
            const Uuid createdUuid = request.createdEntity ? request.createdEntity : Uuid::Create();
            const auto duplicated  = std::make_shared<std::string>();
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, entity, createdUuid, duplicated, targetLayer]() {
                    return impl->CommitLayerEdit(
                        *this, targetLayer,
                        [&]() {
                            const std::string path = impl->PathFor(entity);
                            std::string       outPath;
                            if (!impl->Check(impl->stage->DuplicatePrim(path, {}, {}, createdUuid, outPath)))
                                return false;
                            *duplicated = outPath;
                            return true;
                        },
                        true);
                },
                [this, duplicated, targetLayer]() {
                    return impl->CommitLayerEdit(
                        *this, targetLayer,
                        [&]() { return !duplicated->empty() && impl->Check(impl->stage->RemovePrim(*duplicated)); },
                        true);
                });
        }
        default: return {};
        }
    }

    bool UsdSceneDocument::CanComponent(const editor::SceneComponentRequest &request) const
    {
        if (!impl->stage || !impl->world || request.operation >= editor::SceneComponentOperation::END)
            return false;
        if (impl->PathFor(request.entity).empty())
            return false;
        if (request.componentType == ResolveComponentTypeByName("TransformComponent"))
            return false;
        auto *factory = ComponentFactory::Get();
        if (!factory->GetPersistentDataType(request.componentType))
            return false;
        auto *actor = impl->world->GetActorByUuid(request.entity);
        if (!actor)
            return false;
        const bool hasComponent = actor->GetComponent(request.componentType) != nullptr;
        if (request.operation == editor::SceneComponentOperation::ADD) {
            if (hasComponent || !editor::ComponentEditorRegistry::Get()->AllowsEditorAdd(request.componentType))
                return false;
            if (const auto *info = factory->Find(request.componentType)) {
                for (const auto &reqSub : info->requiredSubSystems) {
                    if (!WorldSubSystemRegistry::Get().IsRegistered(reqSub))
                        return false;
                }
            }
            return true;
        }
        return hasComponent && editor::ComponentEditorRegistry::Get()->AllowsEditorRemove(request.componentType);
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeComponentCommand(const editor::SceneComponentRequest &request)
    {
        if (!CanComponent(request))
            return {};
        const Uuid        entity      = request.entity;
        const Uuid        compId      = request.componentType;
        const std::string compName    = ResolveComponentNameByType(compId);
        const std::string prefix      = std::string(COMP_PREFIX) + compName + ":";
        const bool        adding      = request.operation == editor::SceneComponentOperation::ADD;
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();

        // Snapshot prior edit-layer prim state so Undo restores exact layer cleanliness without leaving ghost attributes.
        const std::string initPath = impl->PathFor(entity);
        std::string       beforeSpec;
        bool              hadBeforeSpec = false;
        impl->stage->ExportEditLayerPrimSpec(initPath, beforeSpec, hadBeforeSpec);

        const auto setPresent = [this, entity, compId, prefix, targetLayer](bool present) {
            return impl->CommitLayerEdit(
                *this, targetLayer,
                [&]() {
                    const std::string path = impl->PathFor(entity);
                    if (path.empty())
                        return false;
                    if (const auto *adapter = UsdComponentAdapterRegistry::Get()->FindByType(compId)) {
                        std::string error;
                        const bool  ok = present ? adapter->AddToPrim(*impl->stage, path, error) : adapter->RemoveFromPrim(*impl->stage, path, error);
                        return ok ? true : impl->Fail(std::move(error));
                    }
                    // Sparse authoring: write only the presence flag so collaborators' field overrides stay conflict-free.
                    return impl->Check(impl->stage->SetAttribute(path, prefix + "present", present));
                },
                true);
        };

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [setPresent, adding]() { return setPresent(adding); },
            [this, entity, compId, prefix, targetLayer, initPath, beforeSpec, hadBeforeSpec, adding]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string path = impl->PathFor(entity);
                        if (path.empty())
                            return false;
                        if (hadBeforeSpec && path == initPath)
                            return impl->Check(impl->stage->RestoreEditLayerPrimSpec(path, beforeSpec));
                        if (!hadBeforeSpec && adding && path == initPath && impl->stage->HasPrimInWeakerLayers(path))
                            return impl->Check(impl->stage->ClearEditLayerPrimOverrides(path));
                        if (const auto *adapter = UsdComponentAdapterRegistry::Get()->FindByType(compId)) {
                            std::string error;
                            const bool  ok = adding ? adapter->RemoveFromPrim(*impl->stage, path, error) : adapter->AddToPrim(*impl->stage, path, error);
                            return ok ? true : impl->Fail(std::move(error));
                        }
                        if (adding)
                            return impl->Check(impl->stage->ClearAttribute(path, prefix + "present"));
                        return impl->Check(impl->stage->SetAttribute(path, prefix + "present", true));
                    },
                    true);
            });
    }

    uint64_t UsdSceneDocument::GetConfigRevision() const
    {
        return impl->configRevision;
    }

    std::vector<std::string> UsdSceneDocument::GetSubSystemNames() const
    {
        std::vector<std::string> names;
        if (!impl->world)
            return names;
        for (const auto &name : WorldSubSystemRegistry::Get().GetNames()) {
            names.emplace_back(name.GetStr());
        }
        std::sort(names.begin(), names.end());
        return names;
    }

    bool UsdSceneDocument::IsSubSystemEnabled(const std::string &name, bool &enabled) const
    {
        if (!impl->stage)
            return false;
        const std::string prefix = std::string(CFG_PREFIX) + name + ":";
        UsdAttributeInfo  presentAttr;
        if (!impl->stage->ReadAttribute(WORLD_CONFIG_PATH, prefix + "present", presentAttr))
            return false;
        if (presentAttr.exists) {
            const auto *present = std::get_if<bool>(&presentAttr.value);
            if (!present || !*present)
                return false;
        } else if (impl->stage->ListAttributes(WORLD_CONFIG_PATH, prefix).empty()) {
            return false;
        }
        UsdAttributeInfo enabledAttr;
        if (!impl->stage->ReadAttribute(WORLD_CONFIG_PATH, prefix + "enabled", enabledAttr))
            return false;
        if (!enabledAttr.exists) {
            enabled = true;
            return true;
        }
        if (const auto *b = std::get_if<bool>(&enabledAttr.value)) {
            enabled = *b;
            return true;
        }
        return false;
    }

    bool UsdSceneDocument::CanClearConfigOpinion(const std::string &name, const editor::PropertyDescriptor &property) const
    {
        if (!impl->stage || !property.IsValid())
            return false;
        const std::string attrName = std::string(CFG_PREFIX) + name + ":" + property.GetName();
        return impl->HasOpinion(WORLD_CONFIG_PATH, attrName);
    }

    Any *UsdSceneDocument::EnsureSubSystemConfig(const std::string &name)
    {
        if (!impl->stage)
            return nullptr;
        const auto *schema = WorldSubSystemRegistry::Get().GetPersistentSchema(Name(name.c_str()));
        if (!schema || !schema->configType)
            return nullptr;
        Any value;
        if (!ReadReflectedObjectFromUsd(*impl->stage, WORLD_CONFIG_PATH, std::string(CFG_PREFIX) + name + ":", schema->configType, value,
                                        MakeProjectReflectionOptions())) {
            value = schema->makeDefaultConfig ? schema->makeDefaultConfig() : MakeAny(schema->configType->registeredId);
        }
        if (!value)
            return nullptr;
        auto [it, inserted] = impl->configCache.insert_or_assign(name, std::move(value));
        (void)inserted;
        return &it->second;
    }

    editor::UndoCommandPtr
    UsdSceneDocument::MakeConfigEditCommand(const std::string &name, const editor::PropertyDescriptor &property, Any value)
    {
        if (!impl->stage || !property.IsValid() || !value || !CanRepresentReflectedTypeInUsd(value.Info()))
            return {};
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string presentAttr = std::string(CFG_PREFIX) + name + ":present";
        const std::string attrName    = std::string(CFG_PREFIX) + name + ":" + property.GetName();
        std::string       beforeSpec;
        bool              hadBeforeSpec = false;
        impl->stage->ExportEditLayerPrimSpec(WORLD_CONFIG_PATH, beforeSpec, hadBeforeSpec);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, presentAttr, attrName, value, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        return impl->Check(impl->stage->EnsureScope(WORLD_CONFIG_PATH)) &&
                               impl->Check(impl->stage->SetAttribute(WORLD_CONFIG_PATH, presentAttr, true)) &&
                               impl->Check(WriteReflectedValueToUsd(*impl->stage, WORLD_CONFIG_PATH, attrName, value, MakeProjectReflectionOptions(false)));
                    },
                    true, true);
            },
            [this, presentAttr, attrName, beforeSpec, hadBeforeSpec, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        if (hadBeforeSpec)
                            return impl->Check(impl->stage->RestoreEditLayerPrimSpec(WORLD_CONFIG_PATH, beforeSpec));
                        return impl->ClearOpinionAttr(WORLD_CONFIG_PATH, attrName) &&
                               impl->Check(impl->stage->ClearAttribute(WORLD_CONFIG_PATH, presentAttr));
                    },
                    true, true);
            });
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeClearConfigOpinionCommand(const std::string &name, const editor::PropertyDescriptor &property)
    {
        if (!impl->stage || !property.IsValid())
            return {};
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string attrName    = std::string(CFG_PREFIX) + name + ":" + property.GetName();
        std::string       beforeSpec;
        bool              hadBeforeSpec = false;
        impl->stage->ExportEditLayerPrimSpec(WORLD_CONFIG_PATH, beforeSpec, hadBeforeSpec);
        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, attrName, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer, [&]() { return impl->ClearOpinionAttr(WORLD_CONFIG_PATH, attrName); }, true, true);
            },
            [this, beforeSpec, hadBeforeSpec, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        return !hadBeforeSpec || impl->Check(impl->stage->RestoreEditLayerPrimSpec(WORLD_CONFIG_PATH, beforeSpec));
                    },
                    true, true);
            });
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeSubSystemEnabledCommand(const std::string &name, bool enabled)
    {
        if (!impl->stage)
            return {};
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string presentAttr = std::string(CFG_PREFIX) + name + ":present";
        const std::string enabledAttr = std::string(CFG_PREFIX) + name + ":enabled";
        UsdAttributeInfo  prevAttr;
        UsdAttributeInfo  prevPresent;
        impl->stage->ReadAttribute(WORLD_CONFIG_PATH, enabledAttr, prevAttr);
        impl->stage->ReadAttribute(WORLD_CONFIG_PATH, presentAttr, prevPresent);
        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, presentAttr, enabledAttr, enabled, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        return impl->Check(impl->stage->EnsureScope(WORLD_CONFIG_PATH)) &&
                               impl->Check(impl->stage->SetAttribute(WORLD_CONFIG_PATH, presentAttr, true)) &&
                               impl->Check(impl->stage->SetAttribute(WORLD_CONFIG_PATH, enabledAttr, enabled));
                    },
                    true, true);
            },
            [this, presentAttr, enabledAttr, prevAttr, prevPresent, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        return impl->RestoreAttribute(WORLD_CONFIG_PATH, enabledAttr, prevAttr) &&
                               impl->RestoreAttribute(WORLD_CONFIG_PATH, presentAttr, prevPresent);
                    },
                    true, true);
            });
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeRemoveSubSystemCommand(const std::string &name)
    {
        if (!impl->stage)
            return {};
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string presentAttr = std::string(CFG_PREFIX) + name + ":present";
        UsdAttributeInfo  prevPresent;
        impl->stage->ReadAttribute(WORLD_CONFIG_PATH, presentAttr, prevPresent);
        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, presentAttr, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        return impl->Check(impl->stage->EnsureScope(WORLD_CONFIG_PATH)) &&
                               impl->Check(impl->stage->SetAttribute(WORLD_CONFIG_PATH, presentAttr, false));
                    },
                    true, true);
            },
            [this, presentAttr, prevPresent, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer, [&]() { return impl->RestoreAttribute(WORLD_CONFIG_PATH, presentAttr, prevPresent); }, true, true);
            });
    }

    std::vector<editor::PropertyObject> UsdSceneDocument::Resolve(const Uuid &selection) const
    {
        std::vector<editor::PropertyObject> objects;
        auto                               *actor = impl->world ? impl->world->GetActorByUuid(selection) : nullptr;
        if (!actor)
            return objects;
        for (const auto &[typeId, comp] : actor->GetComponents()) {
            if (!comp)
                continue;
            editor::PropertyObject object;
            if (editor::ComponentEditorRegistry::Get()->ResolveComponentPropertyObject(*actor, *comp, object)) {
                objects.push_back(std::move(object));
            }
        }
        return objects;
    }

    std::vector<editor::EditorOutlineItem> UsdSceneDocument::Outline() const
    {
        std::vector<editor::EditorOutlineItem> items;
        if (!impl->stage)
            return items;
        for (const auto &prim : impl->stage->CollectPrims()) {
            uint32_t depth = 0;
            for (const char c : prim.path) {
                if (c == '/')
                    ++depth;
            }
            items.push_back({prim.uuid, prim.name, depth > 2 ? depth - 2 : 0});
        }
        return items;
    }

    bool UsdSceneDocument::CanEditProperty(const Uuid &entity, const editor::PropertyDescriptor &property) const
    {
        if (!impl->stage || !property.CanEdit() || impl->PathFor(entity).empty())
            return false;
        if (const auto *adapter = UsdComponentAdapterRegistry::Get()->FindByName(property.GetCategory())) {
            return adapter->CanEditProperty(property.GetName());
        }
        return CanRepresentReflectedTypeInUsd(property.GetType());
    }

    bool UsdSceneDocument::CanClearOpinion(const Uuid &entity, const editor::PropertyDescriptor &property) const
    {
        if (!impl->stage || !property.IsValid())
            return false;
        const std::string path = impl->PathFor(entity);
        if (path.empty())
            return false;
        if (const auto *adapter = UsdComponentAdapterRegistry::Get()->FindByName(property.GetCategory())) {
            return adapter->IsPropertyAuthoredInEditLayer(*impl->stage, path, property.GetName());
        }
        const std::string attrName = std::string(COMP_PREFIX) + property.GetCategory() + ":" + property.GetName();
        return impl->HasOpinion(path, attrName);
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeClearOpinionCommand(const Uuid &entity, const editor::PropertyDescriptor &property)
    {
        const std::string path = impl->PathFor(entity);
        if (path.empty() || !property.IsValid())
            return {};
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string category    = property.GetCategory();
        const std::string propName    = property.GetName();

        std::string beforeSpec;
        bool        hadBeforeSpec = false;
        impl->stage->ExportEditLayerPrimSpec(path, beforeSpec, hadBeforeSpec);

        const bool rebuild = category != "TransformComponent";
        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, entity, category, propName, targetLayer, rebuild]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string p = impl->PathFor(entity);
                        if (p.empty())
                            return false;
                        if (const auto *adapter = UsdComponentAdapterRegistry::Get()->FindByName(category)) {
                            std::string error;
                            if (!adapter->ClearProperty(*impl->stage, p, propName, error))
                                return impl->Fail(std::move(error));
                        } else if (!impl->ClearOpinionAttr(p, std::string(COMP_PREFIX) + category + ":" + propName)) {
                            return false;
                        }
                        return impl->SyncAfterPropertyChange(entity, category, p);
                    },
                    rebuild);
            },
            [this, entity, category, path, beforeSpec, hadBeforeSpec, targetLayer, rebuild]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string p = impl->PathFor(entity);
                        if (p.empty())
                            return false;
                        if (hadBeforeSpec && p == path && !impl->Check(impl->stage->RestoreEditLayerPrimSpec(p, beforeSpec)))
                            return false;
                        return impl->SyncAfterPropertyChange(entity, category, p);
                    },
                    rebuild);
            });
    }

    editor::UndoCommandPtr UsdSceneDocument::MakeEditCommand(const Uuid &entity, const editor::PropertyDescriptor &property, Any value)
    {
        if (!CanEditProperty(entity, property))
            return {};
        const std::string path        = impl->PathFor(entity);
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string category    = property.GetCategory();
        const std::string propName    = property.GetName();

        // Route specialized USD schema components (Transform, Camera, DirectLight) through their unified adapter.
        if (UsdComponentAdapterRegistry::Get()->FindByName(category) != nullptr) {
            std::string beforeSpec;
            bool        hadBeforeSpec = false;
            impl->stage->ExportEditLayerPrimSpec(path, beforeSpec, hadBeforeSpec);

            const bool rebuild = category != "TransformComponent";
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, entity, category, propName, value, targetLayer, rebuild]() {
                    return impl->CommitLayerEdit(
                        *this, targetLayer,
                        [&]() {
                            const std::string p       = impl->PathFor(entity);
                            const auto       *current = UsdComponentAdapterRegistry::Get()->FindByName(category);
                            if (p.empty() || !current)
                                return false;
                            std::string error;
                            if (!current->EditProperty(*impl->stage, p, propName, value, error))
                                return impl->Fail(std::move(error));
                            return impl->SyncAfterPropertyChange(entity, category, p);
                        },
                        rebuild);
                },
                [this, entity, category, propName, path, beforeSpec, hadBeforeSpec, targetLayer, rebuild]() {
                    return impl->CommitLayerEdit(
                        *this, targetLayer,
                        [&]() {
                            const std::string p = impl->PathFor(entity);
                            if (p.empty())
                                return false;
                            if (hadBeforeSpec && p == path) {
                                if (!impl->Check(impl->stage->RestoreEditLayerPrimSpec(p, beforeSpec)))
                                    return false;
                            } else if (const auto *current = UsdComponentAdapterRegistry::Get()->FindByName(category)) {
                                std::string error;
                                if (!current->ClearProperty(*impl->stage, p, propName, error))
                                    return impl->Fail(std::move(error));
                            }
                            return impl->SyncAfterPropertyChange(entity, category, p);
                        },
                        rebuild);
                });
        }

        if (!value || !CanRepresentReflectedTypeInUsd(value.Info()))
            return {};

        const std::string attrName = std::string(COMP_PREFIX) + category + ":" + propName;
        std::string       beforeSpec;
        bool              hadBeforeSpec = false;
        impl->stage->ExportEditLayerPrimSpec(path, beforeSpec, hadBeforeSpec);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, entity, attrName, value, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string p = impl->PathFor(entity);
                        return !p.empty() && impl->Check(WriteReflectedValueToUsd(*impl->stage, p, attrName, value, MakeProjectReflectionOptions(false)));
                    },
                    true);
            },
            [this, entity, attrName, path, beforeSpec, hadBeforeSpec, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() {
                        const std::string p = impl->PathFor(entity);
                        if (p.empty())
                            return false;
                        if (hadBeforeSpec && p == path)
                            return impl->Check(impl->stage->RestoreEditLayerPrimSpec(p, beforeSpec));
                        return impl->ClearOpinionAttr(p, attrName);
                    },
                    true);
            });
    }

} // namespace sky::usd
