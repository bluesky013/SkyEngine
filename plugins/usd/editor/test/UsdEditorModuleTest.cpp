#include <gtest/gtest.h>

#include <content/editor/LayeredSceneDocument.h>
#include <content/scene/SceneInterchange.h>
#include <content/scene/SceneStage.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/extension/EditorHostServices.h>
#include <usd/UsdSceneExporter.h>
#include <usd/UsdSceneImporter.h>
#include <usd/editor/UsdEditorActions.h>

#include <filesystem>

namespace {
    namespace fs = std::filesystem;

    struct ScopedTempDir {
        fs::path path;
        ScopedTempDir()
        {
            path = fs::temp_directory_path() / ("sky_usd_editor_" + sky::Uuid::Create().ToString());
            std::error_code ec;
            fs::remove_all(path, ec);
            fs::create_directories(path, ec);
        }
        ~ScopedTempDir()
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    };
} // namespace

namespace sky::usd {

    TEST(UsdEditorModuleTest, RegistersExportImportActionsOnlyAndExportsActiveLayeredScene)
    {
        ScopedTempDir  tmp;
        const fs::path scenePath = tmp.path / "Demo.world";

        std::unique_ptr<scene::SceneStage> stage;
        ASSERT_TRUE(scene::SceneStage::Create(scenePath.string(), stage, true));
        std::string actorPath;
        ASSERT_TRUE(stage->CreatePrim("/World", "Hero", "Actor", Uuid::Create(), actorPath));
        ASSERT_TRUE(stage->Save());
        stage.reset();

        auto *interchange = scene::SceneInterchangeRegistry::Get();
        ASSERT_TRUE(interchange->RegisterExporter(std::make_shared<UsdSceneExporter>()));
        ASSERT_TRUE(interchange->RegisterImporter(std::make_shared<UsdSceneImporter>()));
        ASSERT_TRUE(editor_ext::RegisterUsdEditorActions());

        // Must NOT register .usda or .usd as live scene document backends.
        EXPECT_FALSE(editor::SceneDocumentBackendRegistry::Get()->Has(".usda"));
        EXPECT_FALSE(editor::SceneDocumentBackendRegistry::Get()->Has(".usd"));

        auto *actions = editor::EditorActionRegistry::Get();
        EXPECT_NE(actions->Find(editor_ext::ACTION_EXPORT_USD_LAYERED), nullptr);
        EXPECT_NE(actions->Find(editor_ext::ACTION_EXPORT_USD_FLATTENED), nullptr);
        EXPECT_NE(actions->Find(editor_ext::ACTION_IMPORT_USD), nullptr);

        editor::SceneDocumentOpenContext openCtx{};
        openCtx.projectDirectory = tmp.path.string();
        openCtx.path             = scenePath.string();
        auto doc                 = std::make_shared<editor::LayeredSceneDocument>(openCtx);
        ASSERT_TRUE(doc->Load()) << doc->GetLastError();

        std::string                openedPath;
        editor::EditorHostServices services;
        services.activeSceneDocument = [&]() -> editor::SceneDocument * { return doc.get(); };
        services.openScene           = [&](const std::string &p, std::string &) {
            openedPath = p;
            return true;
        };
        editor::EditorHostServiceRegistry::Get()->SetProjectRoot(tmp.path.string());
        editor::EditorHostServiceRegistry::Get()->BindServices(services);

        const fs::path outUsd = tmp.path / "exported" / "Demo.usda";
        const auto     expRes = editor_ext::ExportActiveSceneToUsd(scene::SceneExportMode::FLATTENED, outUsd.string());
        ASSERT_TRUE(expRes.ok) << expRes.error;
        EXPECT_TRUE(fs::is_regular_file(outUsd));

        const fs::path importedWorld = tmp.path / "imported" / "DemoImported.world";
        const auto     impRes        = editor_ext::ImportUsdSceneToWorld(outUsd.string(), importedWorld.string(), true);
        ASSERT_TRUE(impRes.ok) << impRes.error;
        EXPECT_TRUE(fs::is_regular_file(importedWorld));
        EXPECT_EQ(openedPath, importedWorld.string());

        editor::EditorHostServiceRegistry::Get()->ClearServices();
        editor_ext::UnregisterUsdEditorActions();
        EXPECT_EQ(actions->Find(editor_ext::ACTION_EXPORT_USD_LAYERED), nullptr);
        EXPECT_EQ(actions->Find(editor_ext::ACTION_EXPORT_USD_FLATTENED), nullptr);
        EXPECT_EQ(actions->Find(editor_ext::ACTION_IMPORT_USD), nullptr);

        interchange->UnregisterExporter("usd");
        interchange->UnregisterImporter("usd");
    }

} // namespace sky::usd
