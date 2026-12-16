#include <gtest/gtest.h>

#include <content/editor/LayeredSceneDocument.h>
#include <content/scene/SceneInterchange.h>
#include <content/scene/SceneStage.h>
#include <editor/core/EditorCore.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/extension/EditorHostServices.h>
#include <usd/UsdSceneExporter.h>
#include <usd/UsdSceneStage.h>
#include <usd/UsdSchemaExporter.h>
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

    TEST(UsdEditorModuleTest, RegistersExportOnlyExtensionAndExportsLiveDirtyScene)
    {
        ScopedTempDir tmp;
        editor::EditorCore core;
        core.Init();

        // Prepare a native layered .world scene on disk.
        const fs::path scenePath = tmp.path / "Demo.world";
        {
            std::unique_ptr<scene::SceneStage> stage;
            ASSERT_TRUE(scene::SceneStage::Create(scenePath.string(), stage, true));
            std::string boxPath;
            ASSERT_TRUE(stage->CreatePrim("/World", "Box", "Actor", Uuid::Create(), boxPath));
            ASSERT_TRUE(stage->SetTranslate(boxPath, Vector3{3.0F, 4.0F, 5.0F}));
            ASSERT_TRUE(stage->Save());
        }

        // Register export-only USD exporter + editor extension.
        UsdSchemaExporterRegistry::Get()->EnsureBuiltinExporters();
        auto *interchange = scene::SceneInterchangeRegistry::Get();
        ASSERT_TRUE(interchange->RegisterExporter(std::make_shared<UsdSceneExporter>()));

        auto extension = editor_ext::CreateUsdEditorExtension();
        ASSERT_NE(extension, nullptr);
        extension->Register();

        auto *actions = editor::EditorActionRegistry::Get();
        EXPECT_NE(actions->Find(editor_ext::ACTION_EXPORT_USD_LAYERED), nullptr);
        EXPECT_NE(actions->Find(editor_ext::ACTION_EXPORT_USD_FLATTENED), nullptr);

        // Open native LayeredSceneDocument, mutate in memory WITHOUT saving, and verify live export captures the edit.
        editor::SceneDocumentOpenContext ctx;
        ctx.path = scenePath.string();
        editor::LayeredSceneDocument doc(ctx);
        ASSERT_TRUE(doc.Load());

        // Mutate the live stage directly via an editor transform command without calling Save().
        ASSERT_NE(doc.GetWorld(), nullptr);
        const auto &actors = doc.GetWorld()->GetActors();
        ASSERT_FALSE(actors.empty());
        editor::SceneTransformState trState;
        ASSERT_TRUE(doc.ReadTransform(actors.front()->GetUuid(), trState));
        Transform moved   = trState.local;
        moved.translation = Vector3{9.0F, 4.0F, 5.0F};
        auto cmd          = doc.MakeTransformCommand(trState, moved);
        ASSERT_NE(cmd, nullptr);
        ASSERT_TRUE(cmd->TryDo());
        EXPECT_TRUE(doc.IsDirty());

        editor::EditorHostServices services;
        services.activeSceneDocument = [&]() -> editor::SceneDocument * { return &doc; };
        editor::EditorHostServiceRegistry::Get()->SetProjectRoot(tmp.path.string());
        editor::EditorHostServiceRegistry::Get()->BindServices(services);

        // Export flattened USD directly from the live dirty document.
        const fs::path outUsd = tmp.path / "exported" / "Demo_live.usda";
        const auto     expRes = editor_ext::ExportActiveSceneToUsd(scene::SceneExportMode::FLATTENED, outUsd.string());
        ASSERT_TRUE(expRes.ok) << expRes.error;
        EXPECT_TRUE(fs::is_regular_file(outUsd));

        // Verify the unsaved in-memory translation (9, 4, 5) was exported!
        std::unique_ptr<UsdSceneStage> exportedUsd;
        ASSERT_TRUE(UsdSceneStage::OpenReadOnly(outUsd.string(), exportedUsd));
        bool foundMovedBox = false;
        for (const auto &prim : exportedUsd->CollectPrims()) {
            if (prim.path == "/World/Box") {
                foundMovedBox = true;
                EXPECT_NEAR(prim.local.translation.x, 9.0F, 1e-4F);
            }
        }
        EXPECT_TRUE(foundMovedBox);

        extension->Unregister();
        EXPECT_EQ(actions->Find(editor_ext::ACTION_EXPORT_USD_LAYERED), nullptr);
        EXPECT_EQ(actions->Find(editor_ext::ACTION_EXPORT_USD_FLATTENED), nullptr);

        interchange->UnregisterExporter("usd");
        editor::EditorHostServiceRegistry::Get()->ClearServices();
        core.Shutdown();
    }

} // namespace sky::usd
