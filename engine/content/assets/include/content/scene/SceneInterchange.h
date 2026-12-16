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
        bool            exportCustomComponents = false;
        bool            copyTextures           = true;
        std::string     projectDirectory;
    };

    struct SceneExportResult {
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

    // Process-wide cross-DLL registry inside Content.Assets.Static so optional export plugins (e.g. SkyUsd.Exporter)
    // expose export capabilities to AssetTool and SandboxEditor with zero engine-to-plugin dependency.
    class SceneInterchangeRegistry final : public Singleton<SceneInterchangeRegistry> {
        friend class Singleton<SceneInterchangeRegistry>;

    public:
        bool RegisterExporter(std::shared_ptr<ISceneExporter> exporter);
        bool UnregisterExporter(const std::string &formatId);
        std::shared_ptr<ISceneExporter> FindExporter(std::string_view formatId) const;
        std::vector<std::shared_ptr<ISceneExporter>> ListExporters() const;

    private:
        SceneInterchangeRegistry() = default;

        mutable std::shared_mutex                                        mutex;
        std::unordered_map<std::string, std::shared_ptr<ISceneExporter>> exporters;
    };

} // namespace sky::scene
