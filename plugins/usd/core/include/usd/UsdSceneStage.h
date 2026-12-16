#pragma once

#include <usd/UsdTypes.h>

#include <memory>
#include <string>
#include <vector>

namespace sky::usd {

    // Export-only OpenUSD stage writer (plus minimal read-only verification helpers for automated tests).
    class SKY_USD_API UsdSceneStage final {
    public:
        static constexpr const char *WORLD_ROOT_PATH = "/World";

        ~UsdSceneStage();
        UsdSceneStage(const UsdSceneStage &)            = delete;
        UsdSceneStage &operator=(const UsdSceneStage &) = delete;

        // Export layer creation factories.
        static Status CreateAssemblyRoot(const std::string              &filePath,
                                         const std::string              &defaultPrimPath,
                                         const std::vector<std::string> &subLayerRelPaths,
                                         std::unique_ptr<UsdSceneStage> &out);
        static Status CreateSubLayerFile(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out);
        static Status CreateAssetLayer(const std::string              &filePath,
                                       const std::string              &defaultPrimPath,
                                       std::unique_ptr<UsdSceneStage> &out);

        // Read-only open for verifying composed export output in tests.
        static Status OpenReadOnly(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out);

        Status Save();

        // Prim, reference, and metadata export writers.
        Status DefinePrimAtPath(const std::string &primPath, const std::string &typeName, bool isOver = false);
        Status EnsureScope(const std::string &scopePath);
        Status SetDefaultPrim(const std::string &primPath);
        Status SetDisplayName(const std::string &primPath, const std::string &displayName);
        Status SetPrimUuid(const std::string &primPath, const Uuid &uuid);
        Status SetPrimActive(const std::string &primPath, bool active);
        Status AddReference(const std::string &primPath, const std::string &assetPath, const std::string &targetPrimPath = {});

        // Transform export writers.
        Status SetTransform(const std::string &primPath, const Transform &local);
        Status SetTranslate(const std::string &primPath, const Vector3 &value);
        Status SetOrient(const std::string &primPath, const Quaternion &value);
        Status SetScale(const std::string &primPath, const Vector3 &value);

        // Standard OpenUSD DCC schema writers (UsdGeom / UsdShade / UsdLux / UsdSkel).
        Status SetCamera(const std::string &primPath, const UsdCameraData &camera);
        Status SetDistantLight(const std::string &primPath, const UsdDistantLightData &light);
        Status SetSphereLight(const std::string &primPath, const UsdSphereLightData &light);
        Status WriteMesh(const std::string &primPath, const UsdMeshGeometryData &mesh);
        Status WritePreviewMaterial(const std::string &materialPath, const UsdPreviewMaterialData &material);
        Status BindMaterial(const std::string &primPath, const std::string &materialPath);
        Status WriteSkeleton(const std::string              &skeletonPath,
                             const std::vector<std::string> &jointNames,
                             const std::vector<Transform>   &bindTransforms,
                             const std::vector<Transform>   &restTransforms);

        // Opt-in custom attribute writer.
        Status SetAttribute(const std::string &primPath, const std::string &attrName, const UsdValue &value);

        // Minimal read-only inspection helper for export verification tests.
        std::vector<UsdPrimInfo> CollectPrims() const;

        static std::string SanitizePrimName(const std::string &name);

    private:
        struct Impl;
        explicit UsdSceneStage(std::unique_ptr<Impl> value);
        std::unique_ptr<Impl> impl;
    };

} // namespace sky::usd
