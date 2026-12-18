#pragma once

#include <content/scene/SceneTypes.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sky::scene {

    // Pure C++20 OpenUSD-inspired composed scene stage supporting LIVRPS Local Sublayers + Prefab References.
    class SceneStage final {
    public:
        static constexpr const char *WORLD_ROOT_PATH = "/World";

        using ChangeCallback = std::function<void(const SceneChangeList &)>;

        ~SceneStage();
        SceneStage(const SceneStage &)            = delete;
        SceneStage &operator=(const SceneStage &) = delete;

        // When createBaseLayer is true, creates an Assembly Root (.world) referencing layers/<stem>/base.layer.world as initial edit layer.
        static SceneStatus Create(const std::string &filePath, std::unique_ptr<SceneStage> &out, bool createBaseLayer = true);
        static SceneStatus CreatePrefab(const std::string &filePath, const std::string &rootPrimName, std::unique_ptr<SceneStage> &out);
        static SceneStatus Open(const std::string           &filePath,
                                std::unique_ptr<SceneStage> &out,
                                SceneLoadPolicy              loadPolicy = SceneLoadPolicy::LOAD_ALL);
        static SceneStatus CreateInMemory(const std::string &identifier, std::unique_ptr<SceneStage> &out);

        SceneStatus Save();
        SceneStatus SaveEditLayer();
        bool        IsDirty() const;
        std::string GetRootLayerPath() const;

        // Sublayer collaboration & stack operations (strongest first).
        std::vector<std::string> GetSubLayers() const;
        std::vector<std::string> GetLocalLayerPaths() const;
        SceneStatus              AddSubLayer(const std::string &relativePath, bool createIfMissing = true);
        SceneStatus              RemoveSubLayer(const std::string &relativePath);
        SceneStatus              ReorderSubLayer(const std::string &relativePath, size_t newIndex);
        SceneStatus              SetLayerMuted(const std::string &layerPathOrRel, bool muted);
        bool                     IsLayerMuted(const std::string &layerPathOrRel) const;
        std::string              GetEditTargetLayerPath() const;
        SceneStatus              SetEditTargetLayer(const std::string &layerPath);
        SceneStatus              ReloadExternalChanges(SceneReloadResult &out);

        // Collects every auxiliary disk file (non-root local sublayers + transitively referenced Prefabs and their sublayers).
        void CollectAuxiliaryFilePaths(std::vector<std::string> &outAbsolutePaths) const;

        // Transient OpenUSD-style SessionLayer (in-memory only, stronger than RootLayer, never dirties disk files).
        SceneStatus SetSessionTransform(const std::string &primPath, const Transform &local);
        SceneStatus ClearSessionTransform(const std::string &primPath);
        void        ClearSessionLayer();
        bool        HasSessionOverrides() const;

        // Read-only layer inspection for exporters (e.g. layered OpenUSD export).
        const SceneLayerData *GetRootLayerData() const;
        const SceneLayerData *GetLayerData(const std::string &layerPath) const;
        std::string           ResolveLayerRelativePath(const std::string &ownerLayerPath, const std::string &relativePath) const;

        void SetChangeCallback(ChangeCallback callback);

        // Lightweight prim header for indexing/outliner views without deep-copying component payloads.
        struct ComposedPrimSummary {
            std::string path;
            std::string name;
            Uuid        uuid;
        };

        // Composed read API.
        std::vector<ComposedPrim>            CollectPrims() const;
        std::vector<ComposedPrimSummary>     CollectPrimSummaries() const;
        SceneStatus                          ReadPrim(const std::string &primPath, ComposedPrim &out) const;
        std::string                          FindPrimPathByUuid(const Uuid &uuid) const;
        bool                                 HasPrimInWeakerOrReferencedLayers(const std::string &primPath) const;
        bool                                 IsPrimDefinedInEditLayer(const std::string &primPath) const;
        SceneStatus                          ReadTransform(const std::string &primPath, ComposedTransform &out) const;
        SceneStatus                          ReadWorldTransform(const std::string &primPath, Transform &out) const;
        SceneStatus                          ReadTransformChannel(const std::string &primPath, TransformChannel channel, ScenePropertyOrigin &out) const;
        SceneStatus                          ReadComponentField(const std::string &primPath,
                                                                const std::string &componentName,
                                                                std::string_view   fieldPath,
                                                                ScenePropertyOrigin &out) const;
        bool                                 HasComponentFieldAuthoredInEditLayer(const std::string &primPath,
                                                                                  const std::string &componentName,
                                                                                  std::string_view   fieldPath) const;
        std::vector<ComposedSubSystemConfig> CollectWorldConfigs() const;
        SceneStatus                          ReadWorldConfig(const std::string &subSystemName, ComposedSubSystemConfig &out) const;
        bool                                 HasWorldConfigFieldAuthoredInEditLayer(const std::string &subSystemName,
                                                                                    std::string_view   fieldPath) const;
        bool                                 IsWorldConfigPresent(const std::string &subSystemName, bool &outEnabled) const;

        // Prim structure authoring (targets active edit layer).
        SceneStatus CreatePrim(const std::string &parentPath,
                               const std::string &name,
                               const std::string &typeName,
                               const Uuid        &uuid,
                               std::string       &outPath);
        SceneStatus RemovePrim(const std::string &primPath);
        SceneStatus SetPrimActive(const std::string &primPath, bool active);
        SceneStatus ClearPrimActive(const std::string &primPath);
        SceneStatus RenamePrim(const std::string &primPath, const std::string &newName, std::string &outPath);
        SceneStatus ReparentPrim(const std::string &primPath, const std::string &newParentPath, std::string &outPath);
        SceneStatus DuplicatePrim(const std::string &primPath,
                                  const std::string &newParentPath,
                                  const std::string &newName,
                                  const Uuid        &rootUuid,
                                  std::string       &outPath);

        // Prefab / Reference authoring (LIVRPS R).
        SceneStatus AddReference(const std::string &primPath, const std::string &relativePrefabPath, const std::string &targetPrimPath = {});
        SceneStatus RemoveReference(const std::string &primPath, const std::string &relativePrefabPath, const std::string &targetPrimPath = {});
        SceneStatus InstantiatePrefab(const std::string &parentPath,
                                      const std::string &name,
                                      const std::string &relativePrefabPath,
                                      const std::string &targetPrimPath,
                                      const Uuid        &rootUuid,
                                      std::string       &outPath);
        SceneStatus SaveSubtreeAsPrefab(const std::string &primPath,
                                        const std::string &prefabAbsolutePath,
                                        bool               replaceWithReference = false);

        // Payload authoring & selective lazy loading (LIVRPS P, weaker than L and R).
        SceneStatus              AddPayload(const std::string &primPath, const std::string &relativePayloadPath, const std::string &targetPrimPath = {});
        SceneStatus              RemovePayload(const std::string &primPath, const std::string &relativePayloadPath, const std::string &targetPrimPath = {});
        SceneStatus              LoadPayload(const std::string &primPath, bool recursive = true);
        SceneStatus              UnloadPayload(const std::string &primPath);
        SceneStatus              LoadAllPayloads();
        SceneStatus              UnloadAllPayloads();
        bool                     IsPayloadLoaded(const std::string &primPath) const;
        std::vector<std::string> CollectPayloadPrimPaths() const;
        SceneLoadPolicy          GetLoadPolicy() const;

        // Spatial streaming cell metadata authoring (compiled to WorldAssetData::cells by SceneWorldCompiler).
        SceneStatus SetPrimStreamingCell(const std::string &primPath, const SceneCellMetadata &cell);
        SceneStatus ClearPrimStreamingCell(const std::string &primPath);

        // Sparse per-channel Transform authoring.
        SceneStatus SetTransform(const std::string &primPath, const Transform &local);
        SceneStatus SetTransformSparse(const std::string &primPath, const Transform &before, const Transform &after);
        SceneStatus SetTranslate(const std::string &primPath, const Vector3 &value);
        SceneStatus SetOrient(const std::string &primPath, const Quaternion &value);
        SceneStatus SetScale(const std::string &primPath, const Vector3 &value);
        SceneStatus ClearTransformChannel(const std::string &primPath, TransformChannel channel);

        // Component & WorldConfig sparse authoring.
        SceneStatus SetComponentPresent(const std::string &primPath, const std::string &componentName, bool present);
        SceneStatus SetComponentField(const std::string &primPath,
                                      const std::string &componentName,
                                      std::string_view   fieldPath,
                                      const SceneValue  &value);
        SceneStatus ClearComponentField(const std::string &primPath, const std::string &componentName, std::string_view fieldPath);
        SceneStatus SetComponentFields(const std::string &primPath, const std::string &componentName, const SceneValueObject &fields);

        SceneStatus SetWorldConfigPresent(const std::string &subSystemName, bool present);
        SceneStatus SetWorldConfigEnabled(const std::string &subSystemName, bool enabled);
        SceneStatus SetWorldConfigField(const std::string &subSystemName, std::string_view fieldPath, const SceneValue &value);
        SceneStatus ClearWorldConfigField(const std::string &subSystemName, std::string_view fieldPath);
        SceneStatus SetWorldConfigFields(const std::string &subSystemName, const SceneValueObject &fields);

        // Surgical Undo/Redo snapshots scoped strictly to targeted opinions or subtrees on the active edit layer.
        SceneStatus SnapshotEditLayerSubtree(const std::string &primPath, std::map<std::string, ScenePrimSpec> &outSpecs) const;
        SceneStatus RestoreEditLayerSubtree(const std::string &primPath, const std::map<std::string, ScenePrimSpec> &specs);
        SceneStatus SnapshotEditLayerDisplayName(const std::string &primPath, bool &hadOpinion, std::string &outValue) const;
        SceneStatus RestoreEditLayerDisplayName(const std::string &primPath, bool hadOpinion, const std::string &value);
        SceneStatus SnapshotEditLayerComponent(const std::string &primPath,
                                               const std::string &componentName,
                                               bool              &hadSpec,
                                               SceneComponentSpec &outSpec) const;
        SceneStatus RestoreEditLayerComponent(const std::string        &primPath,
                                              const std::string        &componentName,
                                              bool                      hadSpec,
                                              const SceneComponentSpec &spec);
        SceneStatus SnapshotEditLayerComponentField(const std::string &primPath,
                                                    const std::string &componentName,
                                                    std::string_view   fieldPath,
                                                    bool              &hadOpinion,
                                                    SceneValue        &outValue) const;
        SceneStatus RestoreEditLayerComponentField(const std::string &primPath,
                                                   const std::string &componentName,
                                                   std::string_view   fieldPath,
                                                   bool               hadOpinion,
                                                   const SceneValue  &value);
        SceneStatus SnapshotEditLayerConfig(const std::string &subSystemName, bool &hadSpec, SceneConfigSpec &outSpec) const;
        SceneStatus RestoreEditLayerConfig(const std::string &subSystemName, bool hadSpec, const SceneConfigSpec &spec);
        SceneStatus SnapshotEditLayerConfigField(const std::string &subSystemName,
                                                 std::string_view   fieldPath,
                                                 bool              &hadOpinion,
                                                 SceneValue        &outValue) const;
        SceneStatus RestoreEditLayerConfigField(const std::string &subSystemName,
                                                std::string_view   fieldPath,
                                                bool               hadOpinion,
                                                const SceneValue  &value);
        SceneStatus SnapshotEditLayerTransform(const std::string &primPath, SceneTransformSpec &outSpec) const;
        SceneStatus RestoreEditLayerTransform(const std::string &primPath, const SceneTransformSpec &spec);

        // In-memory transactional rollback for active edit layer (no JSON serialization overhead).
        SceneStatus SnapshotEditLayerData(SceneLayerData &outData) const;
        SceneStatus RestoreEditLayerData(const SceneLayerData &data);

    private:
        struct Impl;
        explicit SceneStage(std::unique_ptr<Impl> value);
        std::unique_ptr<Impl> impl;
    };

    // Restores the stage's previous edit target on scope exit.
    class ScopedEditLayer final {
    public:
        ScopedEditLayer(SceneStage &targetStage, const std::string &layerPath)
            : stage(targetStage), previous(targetStage.GetEditTargetLayerPath())
        {
            if (layerPath.empty() || layerPath == previous) {
                active = true;
                return;
            }
            if (stage.SetEditTargetLayer(layerPath)) {
                active  = true;
                changed = true;
            }
        }
        ~ScopedEditLayer()
        {
            if (changed && !previous.empty()) {
                stage.SetEditTargetLayer(previous);
            }
        }
        ScopedEditLayer(const ScopedEditLayer &)            = delete;
        ScopedEditLayer &operator=(const ScopedEditLayer &) = delete;
        ScopedEditLayer(ScopedEditLayer &&)                 = delete;
        ScopedEditLayer &operator=(ScopedEditLayer &&)      = delete;
        explicit operator bool() const
        {
            return active;
        }

    private:
        SceneStage &stage;
        std::string previous;
        bool        active  = false;
        bool        changed = false;
    };

} // namespace sky::scene
