#pragma once

#include <content/scene/SceneTypes.h>
#include <core/environment/Singleton.h>
#include <core/util/Uuid.h>

#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::usd {
    class UsdSceneStage;

    // Shared per-export deduplication cache for meshes, materials, skeletons, and copied textures.
    struct UsdAssetExportCache {
        std::string outputDir;
        std::string projectDirectory;
        bool        exportMeshes    = true;
        bool        exportMaterials = true;
        bool        copyTextures    = true;
        // True in FLATTENED mode (assets embedded under /World/_Assets); false in LAYERED mode (external assets/*.usda).
        bool inlineAssets = false;

        std::unordered_map<Uuid, std::string> exportedMeshRefs;
        std::unordered_map<Uuid, std::string> exportedMaterialRefs;
        std::unordered_map<Uuid, std::string> exportedSkeletonRefs;
        std::unordered_map<Uuid, std::string> exportedTextureRelPaths;
        std::vector<std::string>              writtenFiles;
        std::vector<std::string>              warnings;
    };

    struct UsdSchemaExportContext {
        UsdSceneStage               &usdStage;
        const std::string           &primPath;
        const std::string           &layerDir;
        const std::string           &componentName;
        const scene::SceneValueObject &fields;
        bool                         isSparseOverride = false;
        // True once a typed USD schema (Camera, Light, Mesh, SkelRoot) has claimed primPath's typeName.
        bool                         primTypeClaimed  = false;
        UsdAssetExportCache         &cache;
    };

    // Extensible schema exporter mapping a SkyEngine component onto standard OpenUSD schemas.
    class IUsdSchemaExporter {
    public:
        virtual ~IUsdSchemaExporter() = default;
        virtual std::string ComponentName() const                                             = 0;
        virtual bool        ExportComponent(UsdSchemaExportContext &ctx, std::string &error) const = 0;
    };

    // Process-wide cross-DLL registry so engine or external plugins can register custom USD schema exporters.
    class UsdSchemaExporterRegistry final : public Singleton<UsdSchemaExporterRegistry> {
        friend class Singleton<UsdSchemaExporterRegistry>;

    public:
        bool                                Register(std::shared_ptr<IUsdSchemaExporter> exporter);
        bool                                Unregister(const std::string &componentName);
        std::shared_ptr<IUsdSchemaExporter> Find(std::string_view componentName) const;
        void                                EnsureBuiltinExporters();

    private:
        UsdSchemaExporterRegistry() = default;

        mutable std::shared_mutex                                            mutex;
        std::unordered_map<std::string, std::shared_ptr<IUsdSchemaExporter>> exporters;
    };

} // namespace sky::usd
