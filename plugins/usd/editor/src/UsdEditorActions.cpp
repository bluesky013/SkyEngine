#include <usd/editor/UsdEditorActions.h>

#include <content/scene/SceneStage.h>
#include <core/logger/Logger.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/extension/EditorHostServices.h>
#include <usd/UsdTypes.h>

#include <filesystem>

namespace sky::usd::editor_ext {
    namespace fs = std::filesystem;

    namespace {
        constexpr const char *TAG = "UsdEditor";

        bool HasActiveScene()
        {
            const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
            if (!services.activeSceneDocument) {
                return false;
            }
            const auto *doc = services.activeSceneDocument();
            return doc != nullptr && !doc->GetPath().empty();
        }

        std::string DefaultExportOutputPath(const std::string &scenePath, scene::SceneExportMode mode)
        {
            const fs::path    src(scenePath);
            const std::string stem        = src.stem().string().empty() ? "Scene" : src.stem().string();
            const std::string projectRoot = editor::EditorHostServiceRegistry::Get()->GetProjectRoot();
            const fs::path    exportBase  = !projectRoot.empty() ? (fs::path(projectRoot) / "exports" / "usd")
                                                                 : (src.parent_path() / "exports" / "usd");
            if (mode == scene::SceneExportMode::FLATTENED) {
                return (exportBase / (stem + "_flat.usda")).string();
            }
            return (exportBase / stem / (stem + ".usda")).string();
        }
    } // namespace

    scene::SceneExportResult ExportActiveSceneToUsd(scene::SceneExportMode mode, const std::string &outputPathOverride)
    {
        scene::SceneExportResult result;
        const auto               services = editor::EditorHostServiceRegistry::Get()->GetServices();
        auto                    *doc      = services.activeSceneDocument ? services.activeSceneDocument() : nullptr;
        if (!doc || doc->GetPath().empty()) {
            result.error = "No active scene document to export";
            LOG_E(TAG, "%s", result.error.c_str());
            return result;
        }

        const auto exporter = scene::SceneInterchangeRegistry::Get()->FindExporter("usd");
        if (!exporter) {
            result.error = "OpenUSD exporter is not registered (ensure SkyUsd.Interchange is loaded)";
            LOG_E(TAG, "%s", result.error.c_str());
            return result;
        }

        if (doc->IsDirty()) {
            result.warnings.push_back("Active scene has unsaved edits; exporting last saved layered scene from disk");
            LOG_W(TAG, "Active scene '%s' has unsaved edits; exporting saved state from disk", doc->GetPath().c_str());
        }

        std::unique_ptr<scene::SceneStage> stage;
        if (const auto s = scene::SceneStage::Open(doc->GetPath(), stage); !s) {
            result.error = "Failed to open native scene for USD export: " + s.message;
            LOG_E(TAG, "%s", result.error.c_str());
            return result;
        }

        scene::SceneExportOptions opts;
        opts.outputPath       = outputPathOverride.empty() ? DefaultExportOutputPath(doc->GetPath(), mode) : outputPathOverride;
        opts.mode             = mode;
        opts.projectDirectory = editor::EditorHostServiceRegistry::Get()->GetProjectRoot();

        auto exported = exporter->ExportStage(*stage, opts);
        exported.warnings.insert(exported.warnings.begin(), result.warnings.begin(), result.warnings.end());
        if (exported.ok) {
            LOG_I(TAG, "Exported USD scene to '%s' (%zu files, %zu warnings)", opts.outputPath.c_str(),
                  exported.writtenFiles.size(), exported.warnings.size());
        } else {
            LOG_E(TAG, "USD export failed: %s", exported.error.c_str());
        }
        return exported;
    }

    scene::SceneImportResult ImportUsdSceneToWorld(const std::string &inputUsdPath,
                                                   const std::string &outputWorldPath,
                                                   bool               openInEditor)
    {
        scene::SceneImportResult result;
        const auto               importer = scene::SceneInterchangeRegistry::Get()->FindImporter("usd");
        if (!importer) {
            result.error = "OpenUSD importer is not registered (ensure SkyUsd.Interchange is loaded)";
            LOG_E(TAG, "%s", result.error.c_str());
            return result;
        }

        scene::SceneImportOptions opts;
        opts.inputPath        = inputUsdPath;
        opts.outputWorldPath  = outputWorldPath;
        opts.projectDirectory = editor::EditorHostServiceRegistry::Get()->GetProjectRoot();

        result = importer->ImportToLayeredWorld(opts);
        if (!result.ok) {
            LOG_E(TAG, "USD import failed: %s", result.error.c_str());
            return result;
        }

        LOG_I(TAG, "Imported USD '%s' to native layered world '%s' (%zu warnings)", inputUsdPath.c_str(),
              outputWorldPath.c_str(), result.warnings.size());

        if (openInEditor) {
            const auto services = editor::EditorHostServiceRegistry::Get()->GetServices();
            if (services.openScene) {
                std::string openError;
                if (!services.openScene(outputWorldPath, openError)) {
                    result.warnings.push_back("Imported world could not be opened automatically: " + openError);
                    LOG_W(TAG, "Imported world could not be opened automatically: %s", openError.c_str());
                }
            }
        }
        return result;
    }

    bool RegisterUsdEditorActions()
    {
        if (!CheckSdkReady()) {
            return false;
        }
        auto *registry = editor::EditorActionRegistry::Get();

        editor::EditorAction exportLayered;
        exportLayered.id      = ACTION_EXPORT_USD_LAYERED;
        exportLayered.label   = "Export Scene as USD (Layered)";
        exportLayered.menu    = editor::EditorMenu::File;
        exportLayered.submenu = "Export";
        exportLayered.order   = 100;
        exportLayered.enabled = []() { return HasActiveScene() && scene::SceneInterchangeRegistry::Get()->FindExporter("usd") != nullptr; };
        exportLayered.invoke  = []() { (void)ExportActiveSceneToUsd(scene::SceneExportMode::LAYERED); };
        registry->Add(std::move(exportLayered));

        editor::EditorAction exportFlattened;
        exportFlattened.id      = ACTION_EXPORT_USD_FLATTENED;
        exportFlattened.label   = "Export Scene as USD (Flattened)";
        exportFlattened.menu    = editor::EditorMenu::File;
        exportFlattened.submenu = "Export";
        exportFlattened.order   = 110;
        exportFlattened.enabled = []() { return HasActiveScene() && scene::SceneInterchangeRegistry::Get()->FindExporter("usd") != nullptr; };
        exportFlattened.invoke  = []() { (void)ExportActiveSceneToUsd(scene::SceneExportMode::FLATTENED); };
        registry->Add(std::move(exportFlattened));

        editor::EditorAction importUsd;
        importUsd.id      = ACTION_IMPORT_USD;
        importUsd.label   = "Import USD Scene...";
        importUsd.menu    = editor::EditorMenu::File;
        importUsd.submenu = "Import";
        importUsd.order   = 100;
        importUsd.enabled = []() { return scene::SceneInterchangeRegistry::Get()->FindImporter("usd") != nullptr; };
        importUsd.invoke  = []() {
            LOG_I(TAG, "Use AssetTool --import-scene <file.usda> --output <scene.world> or ImportUsdSceneToWorld() to import a USD file");
        };
        registry->Add(std::move(importUsd));
        return true;
    }

    void UnregisterUsdEditorActions()
    {
        auto *registry = editor::EditorActionRegistry::Get();
        registry->Remove("global", ACTION_EXPORT_USD_LAYERED);
        registry->Remove("global", ACTION_EXPORT_USD_FLATTENED);
        registry->Remove("global", ACTION_IMPORT_USD);
    }

} // namespace sky::usd::editor_ext
