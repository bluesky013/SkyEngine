#pragma once

#include <usd/UsdTypes.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sky::usd {

    // Pure OpenUSD stage wrapper supporting assembly root + sublayers, atomic saves, and incremental notices.
    class SKY_USD_API UsdSceneStage final {
    public:
        static constexpr const char *WORLD_ROOT_PATH = "/World";

        using ChangeCallback = std::function<void(const UsdChangeNotice &)>;

        ~UsdSceneStage();
        UsdSceneStage(const UsdSceneStage &)            = delete;
        UsdSceneStage &operator=(const UsdSceneStage &) = delete;

        // When createBaseLayer is true, creates an assembly root referencing layers/<stem>/base.usda as the initial edit layer.
        static Status Create(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out, bool createBaseLayer = true);
        static Status CreateAssemblyRoot(const std::string              &filePath,
                                         const std::string              &defaultPrimPath,
                                         const std::vector<std::string> &subLayerRelPaths,
                                         std::unique_ptr<UsdSceneStage> &out);
        static Status CreateSubLayerFile(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out);
        static Status Open(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out);
        static Status CreateInMemory(const std::string &identifier, std::unique_ptr<UsdSceneStage> &out);

        Status      Save();
        Status      SaveEditLayer();
        Status      SaveLayer(const std::string &layerPath);
        Status      ExportToString(std::string &out) const;
        bool        IsDirty() const;
        bool        IsLayerDirty(const std::string &layerPath) const;
        std::string GetRootLayerPath() const;

        // Sublayer collaboration: root layer acts as assembly manifest; stronger sublayers override weaker sublayers via LIVRPS.
        std::vector<std::string> GetSubLayers() const;
        std::vector<std::string> GetLocalLayerPaths() const;
        bool                     HasLocalLayer(const std::string &layerPath) const;
        Status                   AddSubLayer(const std::string &relativePath, bool createIfMissing = true);
        Status                   RemoveSubLayer(const std::string &relativePath);
        std::string              GetEditTargetLayerPath() const;
        Status                   SetEditTargetLayer(const std::string &layerPath);
        Status                   ReloadExternalChanges(UsdReloadResult &out);

        void SetChangeCallback(ChangeCallback callback);

        std::vector<UsdPrimInfo> CollectPrims() const;
        Status                   ReadPrim(const std::string &primPath, UsdPrimInfo &out) const;
        std::string              FindPrimPathByUuid(const Uuid &uuid) const;
        bool                     HasPrimInWeakerLayers(const std::string &primPath) const;

        Status CreatePrim(const std::string &parentPath,
                          const std::string &name,
                          const std::string &typeName,
                          const Uuid        &uuid,
                          std::string       &outPath);
        Status SetPrimType(const std::string &primPath, const std::string &typeName);
        Status RemovePrim(const std::string &primPath);
        Status SetPrimActive(const std::string &primPath, bool active);
        Status ClearPrimActive(const std::string &primPath);
        // Renaming authors sky:displayName without mutating the Sdf path so collaborator sublayer overrides remain valid.
        Status RenamePrim(const std::string &primPath, const std::string &newName, std::string &outPath);
        Status ReparentPrim(const std::string &primPath, const std::string &newParentPath, std::string &outPath);
        Status DuplicatePrim(const std::string &primPath,
                             const std::string &newParentPath,
                             const std::string &newName,
                             const Uuid        &rootUuid,
                             std::string       &outPath);

        // Snapshots and restores the edit-layer spec of a prim subtree for exact Delete Undo.
        Status ExportEditLayerPrimSpec(const std::string &primPath, std::string &outLayerText, bool &hadSpec) const;
        Status RestoreEditLayerPrimSpec(const std::string &primPath, std::string_view layerText);
        // Removes edit-layer-only properties/typeName from primPath (and prunes empty over) without deactivating weaker prims.
        Status ClearEditLayerPrimOverrides(const std::string &primPath);
        // Snapshots and restores the complete active edit layer for transactional rollback on validation failure.
        Status ExportEditLayerText(std::string &outLayerText) const;
        Status RestoreEditLayerText(std::string_view layerText);
        // Stamps customLayerData skyRole="sublayer" on the root layer (for sublayer preparation without text patching).
        Status MarkAsSubLayer();

        Status ReadTransform(const std::string &primPath, UsdTransformData &out) const;
        Status ReadWorldTransform(const std::string &primPath, Transform &out) const;
        Status SetTransform(const std::string &primPath, const Transform &local);
        Status SetTranslate(const std::string &primPath, const Vector3 &value);
        Status SetOrient(const std::string &primPath, const Quaternion &value);
        Status SetScale(const std::string &primPath, const Vector3 &value);
        Status ClearTransformOp(const std::string &primPath, const std::string &opName);

        Status SetCamera(const std::string &primPath, const UsdCameraData &camera);
        Status SetDistantLight(const std::string &primPath, const UsdDistantLightData &light);
        Status SetSphereLight(const std::string &primPath, const UsdSphereLightData &light);

        // Interchange authoring helpers for layered/flattened USD export.
        Status DefinePrimAtPath(const std::string &primPath, const std::string &typeName, bool isOver = false);
        Status SetDefaultPrim(const std::string &primPath);
        Status SetDisplayName(const std::string &primPath, const std::string &displayName);
        Status SetPrimUuid(const std::string &primPath, const Uuid &uuid);
        Status AddReference(const std::string &primPath, const std::string &assetPath, const std::string &targetPrimPath = {});
        Status WriteMesh(const std::string &primPath, const UsdMeshGeometryData &mesh);
        Status WritePreviewMaterial(const std::string &materialPath, const UsdPreviewMaterialData &material);
        Status BindMaterial(const std::string &primPath, const std::string &materialPath);
        Status WriteSkeleton(const std::string              &skeletonPath,
                             const std::vector<std::string> &jointNames,
                             const std::vector<Transform>   &bindTransforms,
                             const std::vector<Transform>   &restTransforms);

        Status EnsureScope(const std::string &scopePath);
        Status ReadAttribute(const std::string &primPath, const std::string &attrName, UsdAttributeInfo &out) const;
        Status SetAttribute(const std::string &primPath, const std::string &attrName, const UsdValue &value);
        Status ClearAttribute(const std::string &primPath, const std::string &attrName);
        Status ClearAttributesWithPrefix(const std::string &primPath, const std::string &prefix);
        bool   HasAttributeAuthoredWithPrefix(const std::string &primPath, const std::string &prefix) const;
        std::vector<std::string> ListAttributes(const std::string &primPath, const std::string &prefix = {}) const;

        static std::string SanitizePrimName(const std::string &name);
        static bool        IsSubLayerHeader(std::string_view headerText);

    private:
        struct Impl;
        explicit UsdSceneStage(std::unique_ptr<Impl> value);
        std::unique_ptr<Impl> impl;
    };

    // Restores the stage's previous edit target on scope exit.
    class ScopedEditLayer final {
    public:
        ScopedEditLayer(UsdSceneStage &targetStage, const std::string &layerPath)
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
        UsdSceneStage &stage;
        std::string    previous;
        bool           active  = false;
        bool           changed = false;
    };

} // namespace sky::usd
