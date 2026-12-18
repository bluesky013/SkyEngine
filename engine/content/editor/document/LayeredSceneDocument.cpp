#include <content/editor/LayeredSceneDocument.h>

#include <content/assets/WorldAsset.h>
#include <content/scene/SceneInterchange.h>
#include <content/scene/SceneLayer.h>
#include <content/scene/SceneReflection.h>
#include <content/scene/SceneStage.h>
#include <content/scene/SceneWorldCompiler.h>
#include <core/file/FileIO.h>
#include <core/file/FileSystem.h>
#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <unordered_map>

namespace sky::editor {
    namespace {
        namespace fs = std::filesystem;

        class LambdaUndoCommand final : public UndoCommand {
        public:
            LambdaUndoCommand(std::weak_ptr<void> lifetime, std::function<bool()> doFn, std::function<bool()> undoFn)
                : lifetime(std::move(lifetime)), doFn(std::move(doFn)), undoFn(std::move(undoFn))
            {
            }
            CommandExecutionMode GetExecutionMode() const override
            {
                return CommandExecutionMode::HOST_SAFE_TICK;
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

        bool IsFiniteNonZeroScaleTransform(const Transform &t)
        {
            const float values[] = {t.translation.x, t.translation.y, t.translation.z, t.rotation.w, t.rotation.x,
                                    t.rotation.y,    t.rotation.z,    t.scale.x,       t.scale.y,    t.scale.z};
            for (const float v : values) {
                if (!std::isfinite(v)) {
                    return false;
                }
            }
            return t.scale.x != 0.0F && t.scale.y != 0.0F && t.scale.z != 0.0F;
        }

        scene::TransformChannel ToTransformChannel(SceneTransformOperation op)
        {
            switch (op) {
            case SceneTransformOperation::TRANSLATE: return scene::TransformChannel::TRANSLATE;
            case SceneTransformOperation::ROTATE: return scene::TransformChannel::ORIENT;
            case SceneTransformOperation::SCALE: return scene::TransformChannel::SCALE;
            default: return scene::TransformChannel::END;
            }
        }

        std::string ResolvePropertyComponentName(const PropertyDescriptor &property)
        {
            if (property.GetComponentTypeId()) {
                return scene::ResolveComponentNameByType(property.GetComponentTypeId());
            }
            return property.GetCategory();
        }

        scene::TransformChannel TransformChannelForProperty(std::string_view propName)
        {
            if (propName == "translation") {
                return scene::TransformChannel::TRANSLATE;
            }
            if (propName == "rotation") {
                return scene::TransformChannel::ORIENT;
            }
            if (propName == "scale") {
                return scene::TransformChannel::SCALE;
            }
            return scene::TransformChannel::END;
        }

        class PreparedLayeredScene final : public PreparedSceneDocument {
        public:
            PreparedLayeredScene(std::vector<std::string> report,
                                 std::string              assemblyRootJson,
                                 std::string              baseRelPath,
                                 scene::SceneLayerData    baseLayerData)
                : PreparedSceneDocument(std::move(report), std::move(assemblyRootJson))
                , baseRelPath(std::move(baseRelPath))
                , baseLayerData(std::move(baseLayerData))
            {
            }

            bool Commit(const SceneDocumentOpenContext &context, std::shared_ptr<SceneDocument> &out, std::string &error) override
            {
                if (!baseRelPath.empty()) {
                    const fs::path baseFull = fs::path(context.path).parent_path() / baseRelPath;
                    if (const auto s = scene::SaveSceneLayerFileAtomic(baseFull.string(), baseLayerData); !s) {
                        error = s.message;
                        return false;
                    }
                }
                const auto doc = std::make_shared<LayeredSceneDocument>(context);
                if (!doc->Load()) {
                    error = doc->GetLastError();
                    return false;
                }
                out = doc;
                return true;
            }

        private:
            std::string           baseRelPath;
            scene::SceneLayerData baseLayerData;
        };
    } // namespace

    struct LayeredSceneDocument::Impl {
        SceneDocumentOpenContext              context;
        std::unique_ptr<scene::SceneStage>    stage;
        WorldPtr                              world;
        std::unordered_map<Uuid, std::string> uuidToPath;
        std::vector<EditorOutlineItem>        outlineCache;
        std::unordered_map<std::string, Any>  configCache;
        std::string                           lastError;
        uint64_t                              editRevision         = 0;
        uint64_t                              projectionGeneration = 0;
        uint64_t                              configRevision       = 0;
        scene::SceneChangeList                capturedChanges;

        bool      previewActive = false;
        Uuid      previewEntity;
        Transform previewBefore;
        Transform previewLast;

        bool Fail(std::string msg)
        {
            lastError = std::move(msg);
            return false;
        }

        bool Check(const scene::SceneStatus &status)
        {
            return status ? true : Fail(status.message);
        }

        void RefreshIndex()
        {
            uuidToPath.clear();
            outlineCache.clear();
            if (!stage) {
                return;
            }
            const auto summaries = stage->CollectPrimSummaries();
            outlineCache.reserve(summaries.size());
            for (const auto &prim : summaries) {
                if (prim.uuid) {
                    uuidToPath.emplace(prim.uuid, prim.path);
                }
                uint32_t depth = 0;
                for (const char c : prim.path) {
                    if (c == '/') {
                        ++depth;
                    }
                }
                outlineCache.push_back({prim.uuid, prim.name, depth > 2 ? depth - 2 : 0});
            }
        }

        std::string PathFor(const Uuid &entity) const
        {
            const auto it = uuidToPath.find(entity);
            return it == uuidToPath.end() ? std::string{} : it->second;
        }

        bool RebuildWorldProjection()
        {
            if (!stage) {
                return Fail("Scene stage is not open");
            }
            WorldAssetData cooked;
            std::string    error;
            if (!scene::CompileSceneStageToWorld(*stage, cooked, error)) {
                return Fail(std::move(error));
            }
            WorldPtr nextWorld;
            if (!InstantiateWorldAsset(cooked, nextWorld, error)) {
                return Fail(std::move(error));
            }
            world = std::move(nextWorld);
            RefreshIndex();
            configCache.clear();
            ++projectionGeneration;
            return true;
        }

        void SyncWorldTransform(const Uuid &entity, const Transform &local)
        {
            if (auto *actor = world ? world->GetActorByUuid(entity) : nullptr) {
                if (auto *tr = actor->GetComponent<TransformComponent>()) {
                    tr->SetLocalTransform(local);
                }
            }
        }

        bool CanWorldHostComponent(const Uuid &compType) const
        {
            if (!world) {
                return false;
            }
            const auto *info = ComponentFactory::Get()->Find(compType);
            if (!info) {
                return false;
            }
            for (const auto &reqSub : info->requiredSubSystems) {
                if (!world->GetSubSystem(reqSub)) {
                    return false;
                }
            }
            return true;
        }

        // Attempts minimal in-place World sync from SceneChangeList; returns false to request fallback full rebuild.
        bool TryApplyIncrementalSync(const scene::SceneChangeList &changes, bool &validationFailed)
        {
            validationFailed = false;
            if (!world || !stage || changes.fullResync || changes.worldConfigChanged) {
                return false;
            }

            // 1. Detach removed prims (deepest children first so transform hierarchies detach cleanly).
            if (!changes.removedPrims.empty()) {
                std::vector<std::pair<std::string, Uuid>> toRemove;
                for (const auto &[id, p] : uuidToPath) {
                    if (std::find(changes.removedPrims.begin(), changes.removedPrims.end(), p) != changes.removedPrims.end()) {
                        toRemove.emplace_back(p, id);
                    }
                }
                std::sort(toRemove.begin(), toRemove.end(),
                          [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
                for (const auto &[path, id] : toRemove) {
                    (void)path;
                    if (auto *actor = world->GetActorByUuid(id)) {
                        if (!world->DetachFromWorld(actor)) {
                            return false;
                        }
                    }
                }
                RefreshIndex();
            }

            // 2. Attach newly added prims in parent-first depth order.
            if (!changes.addedPrims.empty()) {
                std::vector<std::string> sortedAdded = changes.addedPrims;
                std::sort(sortedAdded.begin(), sortedAdded.end(),
                          [](const std::string &a, const std::string &b) { return a.size() < b.size(); });
                for (const auto &path : sortedAdded) {
                    scene::ComposedPrim prim;
                    if (!stage->ReadPrim(path, prim)) {
                        return false;
                    }
                    auto actor = std::make_unique<Actor>(prim.uuid);
                    actor->SetName(prim.name);
                    auto *tr = actor->AddComponent<TransformComponent>();
                    if (!tr) {
                        return false;
                    }
                    tr->SetLocalTransform(prim.transform.local);

                    for (const auto &[compName, fields] : prim.components) {
                        (void)fields;
                        if (compName == "TransformComponent") {
                            continue;
                        }
                        Uuid        compType;
                        Any         persistent;
                        std::string err;
                        if (!scene::CompileComposedComponent(prim, compName, compType, persistent, err)) {
                            validationFailed = true;
                            Fail(std::move(err));
                            return false;
                        }
                        if (!CanWorldHostComponent(compType)) {
                            return false;
                        }
                        auto *comp = actor->AddComponent(compType);
                        if (!comp) {
                            return false;
                        }
                        if (!comp->ApplyPersistentData(persistent.Data(), err)) {
                            validationFailed = true;
                            Fail(std::move(err));
                            return false;
                        }
                    }

                    Actor *attached = world->TryAttachToWorld(actor);
                    if (!attached) {
                        return false;
                    }
                    if (!prim.parentPath.empty()) {
                        scene::ComposedPrim parentPrim;
                        if (stage->ReadPrim(prim.parentPath, parentPrim)) {
                            if (auto *parentActor = world->GetActorByUuid(parentPrim.uuid)) {
                                if (auto *parentTr = parentActor->GetComponent<TransformComponent>()) {
                                    attached->GetComponent<TransformComponent>()->SetParentPreserveLocal(parentTr);
                                }
                            }
                        }
                    }
                }
                RefreshIndex();
            }

            // 3. Display renames (O(1)).
            if (!changes.renamedPrims.empty()) {
                for (const auto &path : changes.renamedPrims) {
                    scene::ComposedPrim prim;
                    if (!stage->ReadPrim(path, prim)) {
                        return false;
                    }
                    if (auto *actor = world->GetActorByUuid(prim.uuid)) {
                        actor->SetName(prim.name);
                    }
                }
                RefreshIndex();
            }

            // 4. Local transform updates (O(1)).
            for (const auto &path : changes.transformChangedPrims) {
                scene::ComposedPrim prim;
                if (!stage->ReadPrim(path, prim)) {
                    return false;
                }
                SyncWorldTransform(prim.uuid, prim.transform.local);
            }

            // 5. Component additions, removals, and in-place property updates.
            for (const auto &chg : changes.componentChanges) {
                scene::ComposedPrim prim;
                if (!stage->ReadPrim(chg.primPath, prim)) {
                    return false;
                }
                auto *actor = world->GetActorByUuid(prim.uuid);
                if (!actor) {
                    return false;
                }
                if (chg.removed) {
                    const Uuid compType = scene::ResolveComponentTypeByName(chg.componentName);
                    if (actor->GetComponent(compType) && !actor->RemoveComponent(compType)) {
                        return false;
                    }
                    continue;
                }
                Uuid        compType;
                Any         persistent;
                std::string err;
                if (!scene::CompileComposedComponent(prim, chg.componentName, compType, persistent, err)) {
                    validationFailed = true;
                    Fail(std::move(err));
                    return false;
                }
                if (auto *existing = actor->GetComponent(compType)) {
                    if (!existing->ApplyPersistentData(persistent.Data(), err)) {
                        validationFailed = true;
                        Fail(std::move(err));
                        return false;
                    }
                } else {
                    if (!CanWorldHostComponent(compType)) {
                        return false;
                    }
                    auto *added = actor->AddComponent(compType);
                    if (!added) {
                        return false;
                    }
                    if (!added->ApplyPersistentData(persistent.Data(), err)) {
                        actor->RemoveComponent(compType);
                        validationFailed = true;
                        Fail(std::move(err));
                        return false;
                    }
                }
            }

            return true;
        }

        bool CommitLayerEdit(LayeredSceneDocument        &owner,
                             const std::string           &targetLayer,
                             const std::function<bool()> &edit,
                             bool                         bumpConfig = false)
        {
            if (!stage) {
                return Fail("Scene stage is not open");
            }
            scene::ScopedEditLayer scope(*stage, targetLayer);
            if (!scope) {
                return Fail("Target edit layer is no longer loaded");
            }

            scene::SceneLayerData layerBackup;
            const bool            hasBackup = static_cast<bool>(stage->SnapshotEditLayerData(layerBackup));
            const auto            rollback  = [&]() {
                if (hasBackup) {
                    stage->RestoreEditLayerData(layerBackup);
                }
            };

            capturedChanges = {};
            if (!edit()) {
                rollback();
                return false;
            }

            if (!capturedChanges.Empty()) {
                bool validationFailed = false;
                if (!TryApplyIncrementalSync(capturedChanges, validationFailed)) {
                    if (validationFailed || !RebuildWorldProjection()) {
                        rollback();
                        return false;
                    }
                }
            }

            previewActive = false;
            if (bumpConfig || capturedChanges.worldConfigChanged) {
                configCache.clear();
                ++configRevision;
            }
            ++editRevision;
            owner.MarkDirty();
            return true;
        }

        void AttachChangeCapture()
        {
            if (!stage) {
                return;
            }
            stage->SetChangeCallback([this](const scene::SceneChangeList &changes) {
                if (changes.fullResync) {
                    capturedChanges.fullResync = true;
                }
                if (changes.worldConfigChanged) {
                    capturedChanges.worldConfigChanged = true;
                }
                capturedChanges.addedPrims.insert(capturedChanges.addedPrims.end(), changes.addedPrims.begin(), changes.addedPrims.end());
                capturedChanges.removedPrims.insert(capturedChanges.removedPrims.end(), changes.removedPrims.begin(), changes.removedPrims.end());
                capturedChanges.renamedPrims.insert(capturedChanges.renamedPrims.end(), changes.renamedPrims.begin(), changes.renamedPrims.end());
                capturedChanges.transformChangedPrims.insert(capturedChanges.transformChangedPrims.end(), changes.transformChangedPrims.begin(),
                                                             changes.transformChangedPrims.end());
                capturedChanges.componentChanges.insert(capturedChanges.componentChanges.end(), changes.componentChanges.begin(),
                                                        changes.componentChanges.end());
            });
        }
    };

    LayeredSceneDocument::LayeredSceneDocument(const SceneDocumentOpenContext &context)
        : SceneDocument(context.path), impl(std::make_unique<Impl>())
    {
        impl->context = context;
    }

    LayeredSceneDocument::~LayeredSceneDocument()
    {
        InvalidateEditLifetime();
    }

    const scene::SceneStage *LayeredSceneDocument::GetStage() const
    {
        return impl->stage.get();
    }

    std::shared_ptr<PreparedSceneDocument>
    LayeredSceneDocument::Prepare(const SceneDocumentCreateRequest &request, std::vector<std::string> &report, std::string &error)
    {
        std::unique_ptr<scene::SceneStage> stage;
        if (const auto s = scene::SceneStage::CreateInMemory("base.layer.world", stage); !s) {
            error = s.message;
            return {};
        }
        scene::SceneLayerData baseData;
        if (const auto s = stage->SnapshotEditLayerData(baseData); !s) {
            error = s.message;
            return {};
        }
        baseData.role = scene::LayerRole::SUBLAYER;

        const std::string           stem        = scene::SanitizePrimName(fs::path(request.path).stem().string());
        const std::string           baseRelPath = "layers/" + stem + "/base.layer.world";
        const scene::SceneLayerData rootData    = scene::MakeAssemblyRootLayer(baseRelPath);
        std::string                 rootJson;
        if (const auto s = scene::SerializeSceneLayerJson(rootData, rootJson, true); !s) {
            error = s.message;
            return {};
        }
        return std::make_shared<PreparedLayeredScene>(std::move(report), std::move(rootJson), baseRelPath, std::move(baseData));
    }

    bool LayeredSceneDocument::Load()
    {
        return LoadWithPolicy(scene::SceneLoadPolicy::LOAD_ALL);
    }

    bool LayeredSceneDocument::LoadWithPolicy(scene::SceneLoadPolicy policy)
    {
        std::string content;
        if (!ReadString(FilePath(impl->context.path), content)) {
            return impl->Fail("Cannot read scene file: " + impl->context.path);
        }
        const auto kind = scene::DetectWorldFileKind(content, impl->context.path);
        if (kind != scene::WorldFileKind::LAYERED_ASSEMBLY) {
            return impl->Fail("Scene file is not a valid layered .world assembly: " + impl->context.path);
        }

        std::unique_ptr<scene::SceneStage> opened;
        if (!impl->Check(scene::SceneStage::Open(impl->context.path, opened, policy))) {
            return false;
        }
        impl->stage = std::move(opened);
        impl->AttachChangeCapture();
        if (!impl->RebuildWorldProjection()) {
            impl->stage.reset();
            return false;
        }
        ++impl->editRevision;
        ClearDirty();
        return true;
    }

    bool LayeredSceneDocument::Save()
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        if (!impl->Check(impl->stage->Save())) {
            return false;
        }
        ClearDirty();
        return true;
    }

    bool LayeredSceneDocument::SaveActiveLayer()
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        if (!impl->Check(impl->stage->SaveEditLayer())) {
            return false;
        }
        if (!impl->stage->IsDirty()) {
            ClearDirty();
        }
        return true;
    }

    bool LayeredSceneDocument::IsReadOnly() const
    {
        return !impl->stage;
    }

    std::string LayeredSceneDocument::GetReadOnlyReason() const
    {
        return impl->stage ? std::string{} : "Scene is not open";
    }

    std::vector<std::string> LayeredSceneDocument::GetLayerPaths() const
    {
        return impl->stage ? impl->stage->GetLocalLayerPaths() : std::vector<std::string>{};
    }

    std::string LayeredSceneDocument::GetActiveEditLayer() const
    {
        return impl->stage ? impl->stage->GetEditTargetLayerPath() : std::string{};
    }

    bool LayeredSceneDocument::SetActiveEditLayer(const std::string &layerPath)
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        return impl->Check(impl->stage->SetEditTargetLayer(layerPath));
    }

    bool LayeredSceneDocument::AddSubLayer(const std::string &relativePath)
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        if (!impl->Check(impl->stage->AddSubLayer(relativePath, true))) {
            return false;
        }
        MarkDirty();
        return true;
    }

    bool LayeredSceneDocument::RemoveSubLayer(const std::string &relativePath)
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        if (!impl->Check(impl->stage->RemoveSubLayer(relativePath))) {
            return false;
        }
        if (!impl->RebuildWorldProjection()) {
            return false;
        }
        ++impl->editRevision;
        ++impl->configRevision;
        MarkDirty();
        return true;
    }

    bool LayeredSceneDocument::ReorderSubLayer(const std::string &relativePath, size_t newIndex)
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        if (!impl->Check(impl->stage->ReorderSubLayer(relativePath, newIndex))) {
            return false;
        }
        if (!impl->RebuildWorldProjection()) {
            return false;
        }
        ++impl->editRevision;
        ++impl->configRevision;
        MarkDirty();
        return true;
    }

    bool LayeredSceneDocument::SetLayerMuted(const std::string &layerPathOrRel, bool muted)
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        if (!impl->Check(impl->stage->SetLayerMuted(layerPathOrRel, muted))) {
            return false;
        }
        if (!impl->RebuildWorldProjection()) {
            return false;
        }
        ++impl->editRevision;
        ++impl->configRevision;
        return true;
    }

    bool LayeredSceneDocument::IsLayerMuted(const std::string &layerPathOrRel) const
    {
        return impl->stage && impl->stage->IsLayerMuted(layerPathOrRel);
    }

    std::string LayeredSceneDocument::GetDefaultSubLayerExtension() const
    {
        return ".layer.world";
    }

    bool LayeredSceneDocument::ReloadExternalChanges()
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        scene::SceneReloadResult reload;
        if (!impl->Check(impl->stage->ReloadExternalChanges(reload))) {
            return false;
        }
        if (reload.changed) {
            if (!impl->RebuildWorldProjection()) {
                return false;
            }
            ++impl->editRevision;
            ++impl->configRevision;
        }
        if (!reload.skippedDirtyLayers.empty()) {
            return impl->Fail("Skipped reloading dirty layer(s) with unsaved local edits: " + reload.skippedDirtyLayers.front());
        }
        impl->lastError.clear();
        return true;
    }

    bool LayeredSceneDocument::InstantiatePrefab(const std::string &relativePrefabPath, const Uuid &parentEntity, const std::string &name)
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        const std::string parentPath  = parentEntity ? impl->PathFor(parentEntity) : std::string{};
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        return impl->CommitLayerEdit(*this, targetLayer, [&]() {
            std::string createdPath;
            return impl->Check(impl->stage->InstantiatePrefab(parentPath, name, relativePrefabPath, {}, Uuid::Create(), createdPath));
        });
    }

    bool LayeredSceneDocument::SaveSelectionAsPrefab(const Uuid &entity, const std::string &prefabAbsolutePath, bool replaceWithReference)
    {
        if (!impl->stage) {
            return impl->Fail(GetReadOnlyReason());
        }
        const std::string path = impl->PathFor(entity);
        if (path.empty()) {
            return impl->Fail("Selected entity does not exist in scene");
        }
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        return impl->CommitLayerEdit(*this, targetLayer, [&]() {
            return impl->Check(impl->stage->SaveSubtreeAsPrefab(path, prefabAbsolutePath, replaceWithReference));
        });
    }

    bool LayeredSceneDocument::LoadPayload(const std::string &primPath, bool recursive)
    {
        if (!impl->stage) {
            return impl->Fail("Scene stage is not open");
        }
        impl->capturedChanges = {};
        if (!impl->Check(impl->stage->LoadPayload(primPath, recursive))) {
            return false;
        }
        if (!impl->capturedChanges.Empty()) {
            bool validationFailed = false;
            if (!impl->TryApplyIncrementalSync(impl->capturedChanges, validationFailed)) {
                if (validationFailed || !impl->RebuildWorldProjection()) {
                    return false;
                }
            }
        }
        ++impl->editRevision;
        return true;
    }

    bool LayeredSceneDocument::UnloadPayload(const std::string &primPath)
    {
        if (!impl->stage) {
            return impl->Fail("Scene stage is not open");
        }
        impl->capturedChanges = {};
        if (!impl->Check(impl->stage->UnloadPayload(primPath))) {
            return false;
        }
        if (!impl->capturedChanges.Empty()) {
            bool validationFailed = false;
            if (!impl->TryApplyIncrementalSync(impl->capturedChanges, validationFailed)) {
                if (validationFailed || !impl->RebuildWorldProjection()) {
                    return false;
                }
            }
        }
        ++impl->editRevision;
        return true;
    }

    bool LayeredSceneDocument::IsPayloadLoaded(const std::string &primPath) const
    {
        return impl->stage && impl->stage->IsPayloadLoaded(primPath);
    }

    std::vector<std::string> LayeredSceneDocument::CollectPayloadPrimPaths() const
    {
        return impl->stage ? impl->stage->CollectPayloadPrimPaths() : std::vector<std::string>{};
    }

    SceneExportDocumentResult LayeredSceneDocument::ExportScene(const SceneExportDocumentRequest &request) const
    {
        SceneExportDocumentResult out;
        if (!impl->stage) {
            out.error = "Scene stage is not loaded";
            return out;
        }
        const auto exporter = scene::SceneInterchangeRegistry::Get()->FindExporter(request.formatId);
        if (!exporter) {
            out.error = "No scene exporter registered for format '" + request.formatId + "'";
            return out;
        }
        scene::SceneExportOptions opts;
        opts.outputPath             = request.outputPath;
        opts.mode                   = request.flattened ? scene::SceneExportMode::FLATTENED : scene::SceneExportMode::LAYERED;
        opts.exportMeshes           = request.exportMeshes;
        opts.exportMaterials        = request.exportMaterials;
        opts.exportCustomComponents = request.exportCustomComponents;
        opts.copyTextures           = request.copyTextures;
        opts.projectDirectory       = request.projectDirectory;

        const auto res   = exporter->ExportStage(*impl->stage, opts);
        out.ok           = res.ok;
        out.writtenFiles = res.writtenFiles;
        out.warnings     = res.warnings;
        out.error        = res.error;
        return out;
    }

    World *LayeredSceneDocument::GetWorld() const
    {
        return impl->world.Get();
    }

    WorldPtr LayeredSceneDocument::CreatePlayWorld()
    {
        if (!impl->world) {
            impl->Fail("Scene is not loaded");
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

    const std::string &LayeredSceneDocument::GetLastError() const
    {
        return impl->lastError;
    }

    IEditorPropertySource *LayeredSceneDocument::GetPropertySource()
    {
        return impl->stage ? this : nullptr;
    }

    bool LayeredSceneDocument::AllowsStructuralEditing() const
    {
        return impl->stage != nullptr;
    }

    bool LayeredSceneDocument::AllowsWorldConfiguration() const
    {
        return impl->stage != nullptr;
    }

    bool LayeredSceneDocument::SupportsStructureCommands() const
    {
        return impl->stage != nullptr;
    }

    uint64_t LayeredSceneDocument::GetEditRevision() const
    {
        return impl->editRevision;
    }

    uint64_t LayeredSceneDocument::GetProjectionGeneration() const
    {
        return impl->projectionGeneration;
    }

    bool LayeredSceneDocument::ReadTransform(const Uuid &entity, SceneTransformState &out) const
    {
        return SceneDocument::ReadTransform(entity, out);
    }

    bool LayeredSceneDocument::CanEditTransform(const Uuid &entity, SceneTransformOperation operation) const
    {
        return impl->stage != nullptr && operation < SceneTransformOperation::END && !impl->PathFor(entity).empty();
    }

    UndoCommandPtr LayeredSceneDocument::MakeTransformCommand(const SceneTransformState &expected, const Transform &after)
    {
        const std::string path = impl->PathFor(expected.entity);
        if (!impl->stage || path.empty() || expected.revision != impl->editRevision) {
            return {};
        }
        const std::string       targetLayer = impl->stage->GetEditTargetLayerPath();
        const Uuid              entity      = expected.entity;
        const Transform         before      = expected.local;
        scene::SceneTransformSpec prevSpec;
        impl->stage->SnapshotEditLayerTransform(path, prevSpec);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, entity, before, after, targetLayer]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    // Sparse per-channel write: only touches modified TRS channel(s), preserving weaker/Prefab channels.
                    return !p.empty() && impl->Check(impl->stage->SetTransformSparse(p, before, after));
                });
            },
            [this, entity, targetLayer, prevSpec]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    return !p.empty() && impl->Check(impl->stage->RestoreEditLayerTransform(p, prevSpec));
                });
            });
    }

    UndoCommandPtr LayeredSceneDocument::MakeClearTransformCommand(const SceneTransformState &expected)
    {
        return MakeClearTransformCommand(expected, SceneTransformOperation::TRANSLATE);
    }

    UndoCommandPtr LayeredSceneDocument::MakeClearTransformCommand(const SceneTransformState &expected, SceneTransformOperation operation)
    {
        const auto ch = ToTransformChannel(operation);
        if (!impl->stage || ch >= scene::TransformChannel::END) {
            return {};
        }
        const std::string path = impl->PathFor(expected.entity);
        if (path.empty() || expected.revision != impl->editRevision) {
            return {};
        }
        const std::string         targetLayer = impl->stage->GetEditTargetLayerPath();
        const Uuid                entity      = expected.entity;
        scene::SceneTransformSpec prevSpec;
        impl->stage->SnapshotEditLayerTransform(path, prevSpec);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, entity, ch, targetLayer]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    return !p.empty() && impl->Check(impl->stage->ClearTransformChannel(p, ch));
                });
            },
            [this, entity, targetLayer, prevSpec]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    return !p.empty() && impl->Check(impl->stage->RestoreEditLayerTransform(p, prevSpec));
                });
            });
    }

    bool LayeredSceneDocument::PreviewTransform(const SceneTransformState &expected, const Transform &value)
    {
        if (!impl->world || !impl->stage || expected.revision != impl->editRevision) {
            return false;
        }
        auto *actor = impl->world->GetActorByUuid(expected.entity);
        auto *tr    = actor ? actor->GetComponent<TransformComponent>() : nullptr;
        if (!tr) {
            return false;
        }
        if (!impl->previewActive) {
            impl->previewActive = true;
            impl->previewEntity = expected.entity;
            impl->previewBefore = tr->GetLocalTransform();
        }
        impl->previewLast = value;
        tr->SetLocalTransform(value);
        return true;
    }

    bool LayeredSceneDocument::IsTransformPreviewCurrent(const SceneTransformState &expected, const Transform &lastRequested) const
    {
        return impl->previewActive && impl->previewEntity == expected.entity && expected.revision == impl->editRevision &&
               SameSceneTransform(impl->previewLast, lastRequested);
    }

    bool LayeredSceneDocument::CancelTransformPreview(const SceneTransformState &expected, const Transform &)
    {
        if (!impl->previewActive || impl->previewEntity != expected.entity || expected.revision != impl->editRevision) {
            return false;
        }
        impl->SyncWorldTransform(expected.entity, impl->previewBefore);
        impl->previewActive = false;
        return true;
    }

    std::vector<SceneCreationType> LayeredSceneDocument::GetCreationTypes() const
    {
        return {
            {"Actor", "Empty Actor", "Basic", 0},
            {"Camera", "Camera", "Basic", 1},
            {"DirectLight", "Directional Light", "Lights", 2},
            {"PointLight", "Point Light", "Lights", 3},
            {"SpotLight", "Spot Light", "Lights", 4},
        };
    }

    bool LayeredSceneDocument::CanStructure(const SceneStructureRequest &request) const
    {
        if (!impl->stage || request.operation >= SceneStructureOperation::END) {
            return false;
        }
        if (request.operation == SceneStructureOperation::CREATE) {
            return !request.parent || !impl->PathFor(request.parent).empty();
        }
        const std::string entityPath = impl->PathFor(request.expected.entity);
        if (entityPath.empty()) {
            return false;
        }
        if (request.operation == SceneStructureOperation::RENAME) {
            return !request.name.empty();
        }
        if (request.operation == SceneStructureOperation::REPARENT) {
            if (!impl->stage->IsPrimDefinedInEditLayer(entityPath) || impl->stage->HasPrimInWeakerOrReferencedLayers(entityPath)) {
                return false;
            }
            if (request.parent) {
                const std::string parentPath = impl->PathFor(request.parent);
                if (parentPath.empty() || parentPath == entityPath || scene::IsPrimPathDescendantOf(parentPath, entityPath)) {
                    return false;
                }
            }
        }
        return true;
    }

    UndoCommandPtr LayeredSceneDocument::MakeStructureCommand(const SceneStructureRequest &request)
    {
        if (!CanStructure(request)) {
            return {};
        }
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();

        switch (request.operation) {
        case SceneStructureOperation::CREATE: {
            const Uuid        newId      = request.createdEntity ? request.createdEntity : Uuid::Create();
            const std::string parentPath = request.parent ? impl->PathFor(request.parent) : std::string{};
            const std::string name       = request.name.empty() ? "Actor" : request.name;
            const std::string creatorId  = request.creatorId;
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, newId, parentPath, name, creatorId, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        std::string createdPath;
                        if (!impl->Check(impl->stage->CreatePrim(parentPath, name, "Actor", newId, createdPath))) {
                            return false;
                        }
                        if (creatorId == "Camera") {
                            return impl->Check(impl->stage->SetComponentPresent(createdPath, "CameraComponent", true));
                        }
                        if (creatorId == "DirectLight") {
                            return impl->Check(impl->stage->SetComponentPresent(createdPath, "DirectLightComponent", true));
                        }
                        if (creatorId == "PointLight") {
                            return impl->Check(impl->stage->SetComponentPresent(createdPath, "PointLightComponent", true));
                        }
                        if (creatorId == "SpotLight") {
                            return impl->Check(impl->stage->SetComponentPresent(createdPath, "SpotLightComponent", true));
                        }
                        return true;
                    });
                },
                [this, newId, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        const std::string path = impl->PathFor(newId);
                        return !path.empty() && impl->Check(impl->stage->RemovePrim(path));
                    });
                });
        }
        case SceneStructureOperation::RENAME: {
            const Uuid        entity  = request.expected.entity;
            const std::string newName = request.name;
            const std::string path    = impl->PathFor(entity);
            bool              hadPrev = false;
            std::string       prevVal;
            impl->stage->SnapshotEditLayerDisplayName(path, hadPrev, prevVal);

            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, entity, newName, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        const std::string p = impl->PathFor(entity);
                        std::string       outPath;
                        return !p.empty() && impl->Check(impl->stage->RenamePrim(p, newName, outPath));
                    });
                },
                [this, entity, hadPrev, prevVal, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        const std::string p = impl->PathFor(entity);
                        return !p.empty() && impl->Check(impl->stage->RestoreEditLayerDisplayName(p, hadPrev, prevVal));
                    });
                });
        }
        case SceneStructureOperation::REPARENT: {
            const Uuid               entity    = request.expected.entity;
            const Uuid               newParent = request.parent;
            const Uuid               oldParent = request.expected.parent;
            const std::string        path      = impl->PathFor(entity);
            scene::ComposedTransform beforeTr;
            Transform                beforeWorld    = Transform::GetIdentity();
            Transform                newParentWorld = Transform::GetIdentity();
            if (!impl->stage->ReadTransform(path, beforeTr) || !impl->stage->ReadWorldTransform(path, beforeWorld)) {
                return {};
            }
            if (newParent) {
                const std::string newParentPath = impl->PathFor(newParent);
                if (newParentPath.empty() || !impl->stage->ReadWorldTransform(newParentPath, newParentWorld)) {
                    return {};
                }
            }
            const Transform preservedLocal = newParentWorld.GetInverse() * beforeWorld;
            const Transform originalLocal  = beforeTr.local;
            if (!IsFiniteNonZeroScaleTransform(preservedLocal) || !IsFiniteNonZeroScaleTransform(originalLocal)) {
                impl->Fail("Cannot reparent actor because its preserved local transform is non-finite or singular");
                return {};
            }
            const auto reparentTo = [this, entity, targetLayer](const Uuid &parentId, const Transform &localTr) {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p      = impl->PathFor(entity);
                    const std::string parent = parentId ? impl->PathFor(parentId) : std::string{};
                    std::string       outPath;
                    return impl->Check(impl->stage->ReparentPrim(p, parent, outPath)) &&
                           impl->Check(impl->stage->SetTransform(outPath, localTr));
                });
            };
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [reparentTo, newParent, preservedLocal]() { return reparentTo(newParent, preservedLocal); },
                [reparentTo, oldParent, originalLocal]() { return reparentTo(oldParent, originalLocal); });
        }
        case SceneStructureOperation::DELETE_SUBTREE: {
            struct DeleteSnapshot {
                std::string                                primPath;
                std::map<std::string, scene::ScenePrimSpec> specs;
            };
            const auto snapshot = std::make_shared<DeleteSnapshot>();
            snapshot->primPath  = impl->PathFor(request.expected.entity);
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, snapshot, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        return impl->Check(impl->stage->SnapshotEditLayerSubtree(snapshot->primPath, snapshot->specs)) &&
                               impl->Check(impl->stage->RemovePrim(snapshot->primPath));
                    });
                },
                [this, snapshot, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        if (!snapshot->specs.empty()) {
                            return impl->Check(impl->stage->RestoreEditLayerSubtree(snapshot->primPath, snapshot->specs));
                        }
                        return impl->Check(impl->stage->ClearPrimActive(snapshot->primPath));
                    });
                });
        }
        case SceneStructureOperation::DUPLICATE_SUBTREE: {
            const Uuid entity      = request.expected.entity;
            const Uuid createdUuid = request.createdEntity ? request.createdEntity : Uuid::Create();
            const auto duplicated  = std::make_shared<std::string>();
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, entity, createdUuid, duplicated, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        const std::string path = impl->PathFor(entity);
                        std::string       outPath;
                        if (!impl->Check(impl->stage->DuplicatePrim(path, {}, {}, createdUuid, outPath))) {
                            return false;
                        }
                        *duplicated = outPath;
                        return true;
                    });
                },
                [this, duplicated, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        return !duplicated->empty() && impl->Check(impl->stage->RemovePrim(*duplicated));
                    });
                });
        }
        default: return {};
        }
    }

    bool LayeredSceneDocument::CanComponent(const SceneComponentRequest &request) const
    {
        if (!impl->stage || !impl->world || request.operation >= SceneComponentOperation::END) {
            return false;
        }
        if (impl->PathFor(request.entity).empty()) {
            return false;
        }
        if (request.componentType == scene::ResolveComponentTypeByName("TransformComponent")) {
            return false;
        }
        auto *factory = ComponentFactory::Get();
        if (!factory->GetPersistentDataType(request.componentType)) {
            return false;
        }
        auto *actor = impl->world->GetActorByUuid(request.entity);
        if (!actor) {
            return false;
        }
        const bool hasComponent = actor->GetComponent(request.componentType) != nullptr;
        if (request.operation == SceneComponentOperation::ADD) {
            if (hasComponent || !ComponentEditorRegistry::Get()->AllowsEditorAdd(request.componentType)) {
                return false;
            }
            if (const auto *info = factory->Find(request.componentType)) {
                for (const auto &reqSub : info->requiredSubSystems) {
                    if (!WorldSubSystemRegistry::Get().IsRegistered(reqSub)) {
                        return false;
                    }
                }
            }
            return true;
        }
        return hasComponent && ComponentEditorRegistry::Get()->AllowsEditorRemove(request.componentType);
    }

    UndoCommandPtr LayeredSceneDocument::MakeComponentCommand(const SceneComponentRequest &request)
    {
        if (!CanComponent(request)) {
            return {};
        }
        const Uuid        entity      = request.entity;
        const Uuid        compId      = request.componentType;
        const std::string compName    = scene::ResolveComponentNameByType(compId);
        const bool        adding      = request.operation == SceneComponentOperation::ADD;
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string initPath    = impl->PathFor(entity);

        bool                      hadBefore = false;
        scene::SceneComponentSpec beforeSpec;
        impl->stage->SnapshotEditLayerComponent(initPath, compName, hadBefore, beforeSpec);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, entity, compName, adding, targetLayer]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    return !p.empty() && impl->Check(impl->stage->SetComponentPresent(p, compName, adding));
                });
            },
            [this, entity, compName, hadBefore, beforeSpec, targetLayer]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    return !p.empty() && impl->Check(impl->stage->RestoreEditLayerComponent(p, compName, hadBefore, beforeSpec));
                });
            });
    }

    uint64_t LayeredSceneDocument::GetConfigRevision() const
    {
        return impl->configRevision;
    }

    std::vector<std::string> LayeredSceneDocument::GetSubSystemNames() const
    {
        std::vector<std::string> names;
        if (!impl->world) {
            return names;
        }
        for (const auto &name : WorldSubSystemRegistry::Get().GetNames()) {
            names.emplace_back(name.GetStr());
        }
        std::sort(names.begin(), names.end());
        return names;
    }

    bool LayeredSceneDocument::IsSubSystemEnabled(const std::string &name, bool &enabled) const
    {
        return impl->stage && impl->stage->IsWorldConfigPresent(name, enabled);
    }

    bool LayeredSceneDocument::CanClearConfigOpinion(const std::string &name, const PropertyDescriptor &property) const
    {
        return impl->stage && property.IsValid() && impl->stage->HasWorldConfigFieldAuthoredInEditLayer(name, property.GetName());
    }

    Any *LayeredSceneDocument::EnsureSubSystemConfig(const std::string &name)
    {
        if (!impl->stage) {
            return nullptr;
        }
        const auto *schema = WorldSubSystemRegistry::Get().GetPersistentSchema(Name(name.c_str()));
        if (!schema || !schema->configType) {
            return nullptr;
        }
        Any                            value;
        scene::ComposedSubSystemConfig cfg;
        if (impl->stage->ReadWorldConfig(name, cfg)) {
            if (!scene::ReadReflectedObjectFromFields(cfg.fields, schema->configType, value, scene::MakeProjectReflectionOptions())) {
                value = schema->makeDefaultConfig ? schema->makeDefaultConfig() : MakeAny(schema->configType->registeredId);
            }
        } else {
            value = schema->makeDefaultConfig ? schema->makeDefaultConfig() : MakeAny(schema->configType->registeredId);
        }
        if (!value) {
            return nullptr;
        }
        auto [it, inserted] = impl->configCache.insert_or_assign(name, std::move(value));
        (void)inserted;
        return &it->second;
    }

    UndoCommandPtr LayeredSceneDocument::MakeConfigEditCommand(const std::string &name, const PropertyDescriptor &property, Any value)
    {
        if (!impl->stage || !property.IsValid() || !value || !scene::CanRepresentReflectedType(value.Info())) {
            return {};
        }
        scene::SceneValue encoded;
        if (!impl->Check(scene::ReflectedValueToSceneValue(value, encoded, scene::MakeProjectReflectionOptions(false)))) {
            return {};
        }
        const std::string       targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string       fieldName   = property.GetName();
        bool                    hadConfig   = false;
        scene::SceneConfigSpec  prevConfig;
        impl->stage->SnapshotEditLayerConfig(name, hadConfig, prevConfig);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, name, fieldName, encoded, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer, [&]() { return impl->Check(impl->stage->SetWorldConfigField(name, fieldName, encoded)); }, true);
            },
            [this, name, hadConfig, prevConfig, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer, [&]() { return impl->Check(impl->stage->RestoreEditLayerConfig(name, hadConfig, prevConfig)); }, true);
            });
    }

    UndoCommandPtr LayeredSceneDocument::MakeClearConfigOpinionCommand(const std::string &name, const PropertyDescriptor &property)
    {
        if (!impl->stage || !property.IsValid()) {
            return {};
        }
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string fieldName   = property.GetName();
        bool              hadField    = false;
        scene::SceneValue prevVal;
        impl->stage->SnapshotEditLayerConfigField(name, fieldName, hadField, prevVal);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, name, fieldName, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer, [&]() { return impl->Check(impl->stage->ClearWorldConfigField(name, fieldName)); }, true);
            },
            [this, name, fieldName, hadField, prevVal, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer,
                    [&]() { return impl->Check(impl->stage->RestoreEditLayerConfigField(name, fieldName, hadField, prevVal)); }, true);
            });
    }

    UndoCommandPtr LayeredSceneDocument::MakeSubSystemEnabledCommand(const std::string &name, bool enabled)
    {
        if (!impl->stage) {
            return {};
        }
        const std::string      targetLayer = impl->stage->GetEditTargetLayerPath();
        bool                   hadConfig   = false;
        scene::SceneConfigSpec prevConfig;
        impl->stage->SnapshotEditLayerConfig(name, hadConfig, prevConfig);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, name, enabled, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer, [&]() { return impl->Check(impl->stage->SetWorldConfigEnabled(name, enabled)); }, true);
            },
            [this, name, hadConfig, prevConfig, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer, [&]() { return impl->Check(impl->stage->RestoreEditLayerConfig(name, hadConfig, prevConfig)); }, true);
            });
    }

    UndoCommandPtr LayeredSceneDocument::MakeRemoveSubSystemCommand(const std::string &name)
    {
        if (!impl->stage) {
            return {};
        }
        const std::string      targetLayer = impl->stage->GetEditTargetLayerPath();
        bool                   hadConfig   = false;
        scene::SceneConfigSpec prevConfig;
        impl->stage->SnapshotEditLayerConfig(name, hadConfig, prevConfig);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, name, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer, [&]() { return impl->Check(impl->stage->SetWorldConfigPresent(name, false)); }, true);
            },
            [this, name, hadConfig, prevConfig, targetLayer]() {
                return impl->CommitLayerEdit(
                    *this, targetLayer, [&]() { return impl->Check(impl->stage->RestoreEditLayerConfig(name, hadConfig, prevConfig)); }, true);
            });
    }

    std::vector<PropertyObject> LayeredSceneDocument::Resolve(const Uuid &selection) const
    {
        std::vector<PropertyObject> objects;
        auto                       *actor = impl->world ? impl->world->GetActorByUuid(selection) : nullptr;
        if (!actor) {
            return objects;
        }
        for (const auto &[typeId, comp] : actor->GetComponents()) {
            if (!comp) {
                continue;
            }
            PropertyObject object;
            if (ComponentEditorRegistry::Get()->ResolveComponentPropertyObject(*actor, *comp, object)) {
                objects.push_back(std::move(object));
            }
        }
        return objects;
    }

    std::vector<EditorOutlineItem> LayeredSceneDocument::Outline() const
    {
        return impl->outlineCache;
    }

    bool LayeredSceneDocument::CanEditProperty(const Uuid &entity, const PropertyDescriptor &property) const
    {
        if (!impl->stage || !property.CanEdit() || impl->PathFor(entity).empty()) {
            return false;
        }
        const std::string compName = ResolvePropertyComponentName(property);
        if (compName == "TransformComponent") {
            return TransformChannelForProperty(property.GetName()) < scene::TransformChannel::END;
        }
        return scene::CanRepresentReflectedType(property.GetType());
    }

    bool LayeredSceneDocument::CanClearOpinion(const Uuid &entity, const PropertyDescriptor &property) const
    {
        if (!impl->stage || !property.IsValid()) {
            return false;
        }
        const std::string path = impl->PathFor(entity);
        if (path.empty()) {
            return false;
        }
        const std::string compName = ResolvePropertyComponentName(property);
        if (compName == "TransformComponent") {
            const auto ch = TransformChannelForProperty(property.GetName());
            if (ch >= scene::TransformChannel::END) {
                return false;
            }
            scene::ScenePropertyOrigin origin;
            return impl->stage->ReadTransformChannel(path, ch, origin) && origin.authoredInEditLayer;
        }
        return impl->stage->HasComponentFieldAuthoredInEditLayer(path, compName, property.GetName());
    }

    UndoCommandPtr LayeredSceneDocument::MakeClearOpinionCommand(const Uuid &entity, const PropertyDescriptor &property)
    {
        const std::string path = impl->PathFor(entity);
        if (!impl->stage || path.empty() || !property.IsValid()) {
            return {};
        }
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string category    = ResolvePropertyComponentName(property);
        const std::string propName    = property.GetName();

        if (category == "TransformComponent") {
            const auto ch = TransformChannelForProperty(propName);
            if (ch >= scene::TransformChannel::END) {
                return {};
            }
            scene::SceneTransformSpec prevSpec;
            impl->stage->SnapshotEditLayerTransform(path, prevSpec);
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, entity, ch, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        const std::string p = impl->PathFor(entity);
                        return !p.empty() && impl->Check(impl->stage->ClearTransformChannel(p, ch));
                    });
                },
                [this, entity, prevSpec, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        const std::string p = impl->PathFor(entity);
                        return !p.empty() && impl->Check(impl->stage->RestoreEditLayerTransform(p, prevSpec));
                    });
                });
        }

        bool              hadField = false;
        scene::SceneValue prevVal;
        impl->stage->SnapshotEditLayerComponentField(path, category, propName, hadField, prevVal);
        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, entity, category, propName, targetLayer]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    return !p.empty() && impl->Check(impl->stage->ClearComponentField(p, category, propName));
                });
            },
            [this, entity, category, propName, hadField, prevVal, targetLayer]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    return !p.empty() && impl->Check(impl->stage->RestoreEditLayerComponentField(p, category, propName, hadField, prevVal));
                });
            });
    }

    UndoCommandPtr LayeredSceneDocument::MakeEditCommand(const Uuid &entity, const PropertyDescriptor &property, Any value)
    {
        if (!CanEditProperty(entity, property)) {
            return {};
        }
        const std::string path        = impl->PathFor(entity);
        const std::string targetLayer = impl->stage->GetEditTargetLayerPath();
        const std::string category    = ResolvePropertyComponentName(property);
        const std::string propName    = property.GetName();

        if (category == "TransformComponent") {
            const auto ch = TransformChannelForProperty(propName);
            if (ch >= scene::TransformChannel::END) {
                return {};
            }
            scene::SceneTransformSpec prevSpec;
            impl->stage->SnapshotEditLayerTransform(path, prevSpec);
            return std::make_unique<LambdaUndoCommand>(
                GetEditLifetime(),
                [this, entity, ch, value, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        const std::string p = impl->PathFor(entity);
                        if (p.empty()) {
                            return false;
                        }
                        if (ch == scene::TransformChannel::TRANSLATE) {
                            const auto *v = value.GetAsConst<Vector3>();
                            return v ? impl->Check(impl->stage->SetTranslate(p, *v)) : impl->Fail("translation expects Vector3");
                        }
                        if (ch == scene::TransformChannel::ORIENT) {
                            Quaternion q;
                            if (const auto *euler = value.GetAsConst<Vector3>()) {
                                q.FromEulerYZX(*euler);
                            } else if (const auto *quat = value.GetAsConst<Quaternion>()) {
                                q = *quat;
                            } else {
                                return impl->Fail("rotation expects Vector3 Euler or Quaternion");
                            }
                            return impl->Check(impl->stage->SetOrient(p, q));
                        }
                        const auto *s = value.GetAsConst<Vector3>();
                        return s ? impl->Check(impl->stage->SetScale(p, *s)) : impl->Fail("scale expects Vector3");
                    });
                },
                [this, entity, prevSpec, targetLayer]() {
                    return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                        const std::string p = impl->PathFor(entity);
                        return !p.empty() && impl->Check(impl->stage->RestoreEditLayerTransform(p, prevSpec));
                    });
                });
        }

        if (!value || !scene::CanRepresentReflectedType(value.Info())) {
            return {};
        }
        scene::SceneValue encoded;
        if (!impl->Check(scene::ReflectedValueToSceneValue(value, encoded, scene::MakeProjectReflectionOptions(false)))) {
            return {};
        }
        bool              hadField = false;
        scene::SceneValue prevVal;
        impl->stage->SnapshotEditLayerComponentField(path, category, propName, hadField, prevVal);

        return std::make_unique<LambdaUndoCommand>(
            GetEditLifetime(),
            [this, entity, category, propName, encoded, targetLayer]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    return !p.empty() && impl->Check(impl->stage->SetComponentField(p, category, propName, encoded));
                });
            },
            [this, entity, category, propName, hadField, prevVal, targetLayer]() {
                return impl->CommitLayerEdit(*this, targetLayer, [&]() {
                    const std::string p = impl->PathFor(entity);
                    return !p.empty() && impl->Check(impl->stage->RestoreEditLayerComponentField(p, category, propName, hadField, prevVal));
                });
            });
    }

} // namespace sky::editor
