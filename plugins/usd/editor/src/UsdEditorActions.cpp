#include <usd/editor/UsdEditorActions.h>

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
            return true;
        }

        class UsdEditorExtension final : public editor::EditorExtension {
        public:
            const char *GetName() const override
            {
                return "SkyUsd.Editor";
            }

            void Register() override
            {
                (void)RegisterUsdEditorActions();
            }

            void Unregister() override
            {
                UnregisterUsdEditorActions();
            }
        };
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

        editor::SceneExportDocumentRequest req;
        req.formatId         = "usd";
        req.outputPath       = outputPathOverride.empty() ? DefaultExportOutputPath(doc->GetPath(), mode) : outputPathOverride;
        req.projectDirectory = editor::EditorHostServiceRegistry::Get()->GetProjectRoot();
        req.flattened        = (mode == scene::SceneExportMode::FLATTENED);

        const auto exported = doc->ExportScene(req);
        result.ok           = exported.ok;
        result.writtenFiles = exported.writtenFiles;
        result.warnings     = exported.warnings;
        result.error        = exported.error;

        if (result.ok) {
            LOG_I(TAG, "Exported USD scene to '%s' (%zu files, %zu warnings)", req.outputPath.c_str(),
                  result.writtenFiles.size(), result.warnings.size());
        } else {
            LOG_E(TAG, "USD export failed: %s", result.error.c_str());
        }
        return result;
    }

    bool IsUsdExportReady()
    {
        return static_cast<bool>(CheckSdkReady());
    }

    void UnregisterUsdEditorActions()
    {
        auto *registry = editor::EditorActionRegistry::Get();
        registry->Remove("global", ACTION_EXPORT_USD_LAYERED);
        registry->Remove("global", ACTION_EXPORT_USD_FLATTENED);
    }

    editor::EditorExtensionPtr CreateUsdEditorExtension()
    {
        return std::make_unique<UsdEditorExtension>();
    }

} // namespace sky::usd::editor_ext
