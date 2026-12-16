#pragma once

#include <core/environment/Singleton.h>

#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::scene {
    class SceneStage;

    enum class SceneExportMode : uint32_t {
        LAYERED,
        FLATTENED,
        END
    };

    struct SceneExportOptions {
        std::string     outputPath;
        SceneExportMode mode                   = SceneExportMode::LAYERED;
        bool            exportMeshes           = true;
        bool            exportMaterials        = true;
        bool            exportCustomComponents = true;
        bool            copyTextures           = true;
        std::string     projectDirectory;
    };

    struct SceneExportResult {
        bool                     ok = false;
        std::vector<std::string> writtenFiles;
        std::vector<std::string> warnings;
        std::string              error;
    };

    struct SceneImportOptions {
        std::string inputPath;
        std::string outputWorldPath;
        std::string projectDirectory;
    };

    struct SceneImportResult {
        bool                     ok = false;
        std::vector<std::string> writtenFiles;
        std::vector<std::string> warnings;
        std::string              error;
    };

    class ISceneExporter {
    public:
        virtual ~ISceneExporter() = default;
        virtual std::string              FormatId() const    = 0;
        virtual std::string              DisplayName() const = 0;
        virtual std::vector<std::string> Extensions() const  = 0;
        virtual SceneExportResult        ExportStage(const SceneStage &stage, const SceneExportOptions &options) const = 0;
    };

    class ISceneImporter {
    public:
        virtual ~ISceneImporter() = default;
        virtual std::string              FormatId() const    = 0;
        virtual std::string              DisplayName() const = 0;
        virtual std::vector<std::string> Extensions() const  = 0;
        virtual SceneImportResult        ImportToLayeredWorld(const SceneImportOptions &options) const = 0;
    };

    // Process-wide cross-DLL registry inside Content.Assets.Static so optional plugins (e.g. SkyUsd.Interchange)
    // expose export/import capabilities to AssetTool and SandboxEditor with zero engine-to-plugin dependency.
    class SceneInterchangeRegistry final : public Singleton<SceneInterchangeRegistry> {
        friend class Singleton<SceneInterchangeRegistry>;

    public:
        bool RegisterExporter(std::shared_ptr<ISceneExporter> exporter);
        bool UnregisterExporter(const std::string &formatId);
        std::shared_ptr<ISceneExporter> FindExporter(std::string_view formatId) const;
        std::vector<std::shared_ptr<ISceneExporter>> ListExporters() const;

        bool RegisterImporter(std::shared_ptr<ISceneImporter> importer);
        bool UnregisterImporter(const std::string &formatId);
        std::shared_ptr<ISceneImporter> FindImporter(std::string_view formatId) const;
        std::shared_ptr<ISceneImporter> FindImporterByExtension(std::string_view ext) const;
        std::vector<std::shared_ptr<ISceneImporter>> ListImporters() const;

    private:
        SceneInterchangeRegistry() = default;

        mutable std::shared_mutex                                          mutex;
        std::unordered_map<std::string, std::shared_ptr<ISceneExporter>>   exporters;
        std::unordered_map<std::string, std::shared_ptr<ISceneImporter>>   importers;
    };

} // namespace sky::scene
