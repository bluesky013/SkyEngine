//
// Created on 2026/12/13.
//

#include <editor/core/asset/AssetViewData.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/ui/EditorPanelProvider.h>
#include <editor/widgets/ReflectedFormView.h>
#include <filesystem>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/Interface.h>
#include <framework/world/World.h>
#include <gtest/gtest.h>
#include <weather/IWeatherSession.h>
#include <weather/assets/WeatherPresetAsset.h>
#include <weather/builder/WeatherPresetBuilder.h>
#include <weather/editor/WeatherEditor.h>
#include <weather/world/WeatherSystem.h>

using namespace sky;
using namespace sky::weather;
using namespace sky::weather::editor;

TEST(WeatherEditor, PresetDocumentLoadEditUndoRedoSaveAndRejectInvalid)
{
    std::string storedText = R"({"version":1,"state":{"temperature":290.0,"humidity":0.4,"wind":[1,0,0],"rainRate":0.0,"snowRate":0.0,"cloudCoverage":0.25,"extinction":0.001}})";
    WeatherPresetStorage storage;
    storage.read = [&](std::string &out) {
        out = storedText;
        return FileOperationStatus{};
    };
    storage.write = [&](std::string_view text) {
        storedText.assign(text.data(), text.size());
        return FileOperationStatus{};
    };

    Uuid cookedAsset;
    storage.requestCook = [&](const Uuid &id) { cookedAsset = id; };

    const Uuid presetId = Uuid::Create();
    WeatherPresetDocument doc(presetId, storage);
    ASSERT_TRUE(doc.Load()) << doc.LastError();
    EXPECT_TRUE(doc.IsLoaded());
    EXPECT_FALSE(doc.IsDirty());
    EXPECT_FLOAT_EQ(doc.Source().state.cloudCoverage, 0.25f);

    WeatherPresetSourceData next = doc.Source();
    next.state.cloudCoverage     = 0.85f;
    next.state.rainRate          = 0.009f;
    ASSERT_TRUE(doc.Apply("Make Stormy", next));
    EXPECT_TRUE(doc.IsDirty());
    EXPECT_FLOAT_EQ(doc.Source().state.cloudCoverage, 0.85f);

    // Invalid edit is rejected without mutating source or history.
    WeatherPresetSourceData invalid = next;
    invalid.state.humidity          = 2.f;
    EXPECT_FALSE(doc.Apply("Invalid Humidity", invalid));
    EXPECT_FLOAT_EQ(doc.Source().state.humidity, 0.4f);

    ASSERT_TRUE(doc.Commands().Undo());
    EXPECT_FLOAT_EQ(doc.Source().state.cloudCoverage, 0.25f);
    ASSERT_TRUE(doc.Commands().Redo());
    EXPECT_FLOAT_EQ(doc.Source().state.cloudCoverage, 0.85f);

    ASSERT_TRUE(doc.Save()) << doc.LastError();
    EXPECT_FALSE(doc.IsDirty());
    EXPECT_EQ(cookedAsset, presetId);

    WeatherPresetSourceData reparsed;
    std::string             parseError;
    ASSERT_TRUE(ParseWeatherPresetSource(storedText, reparsed, parseError)) << parseError;
    EXPECT_FLOAT_EQ(reparsed.state.cloudCoverage, 0.85f);
    EXPECT_FLOAT_EQ(reparsed.state.rainRate, 0.009f);

    // Reflected editor view binds cleanly to WeatherPresetSourceData.
    WeatherPresetEditorView view(doc, nullptr);
    ASSERT_NE(view.FormView(), nullptr);
    EXPECT_FALSE(view.Editing());
}

TEST(WeatherEditor, PreviewPanelControlsLiveSessionAndPresetLayerNonDestructively)
{
    std::string regError;
    ASSERT_TRUE(RegisterWeatherWorld(regError)) << regError;
    RegisterWeatherBuilder();
    RegisterWeatherAssetViews();

    std::error_code fsError;
    const auto      root = std::filesystem::temp_directory_path(fsError) / ("sky-weather-editor-" + Uuid::Create().ToString());
    ASSERT_FALSE(fsError);
    {
        NativeFileSystemPtr sourceFs = new NativeFileSystem(FilePath(root / "assets"));
        NativeFileSystemPtr products = new NativeFileSystem(FilePath(root / "products"));
        auto               *catalog  = AssetDataBase::Get();
        catalog->SetWorkSpaceFs(sourceFs);
        auto *manager = AssetManager::Get();
        manager->SetSourceCatalog(catalog);
        manager->AddAssetProductBundle(new HashedAssetBundle(products, "weather-editor-test"));

        const auto file   = sourceFs->CreateOrOpenFile("blizzard.wpreset");
        const auto stream = file->WriteAsArchive();
        const std::string json =
            R"({"version":1,"state":{"temperature":262.0,"humidity":0.95,"wind":[15,0,-5],"rainRate":0.0,"snowRate":0.015,"cloudCoverage":1.0,"extinction":0.02}})";
        ASSERT_TRUE(stream->SaveRaw(json.data(), json.size()));
        stream->Flush();
        const auto info = catalog->RegisterAsset("blizzard.wpreset", false);
        ASSERT_NE(info, nullptr);
        AssetBuildResult buildResult;
        AssetBuilderManager::Get()->RequestCook(info->uuid, "weather-editor-test", [&](const AssetBuildResult &r) { buildResult = r; });
        AssetExecutor::Get()->WaitForAll();
        ASSERT_EQ(buildResult.retCode, AssetBuildRetCode::SUCCESS) << buildResult.error;

        // AssetViewDataProvider exposes read-only summary for cooked WeatherPreset.
        const std::string presetType(AssetTraits<WeatherPresetAsset>::ASSET_TYPE);
        ASSERT_TRUE(sky::editor::AssetViewDataRegistry::Get()->Has(presetType));
        const auto summary = sky::editor::AssetViewDataRegistry::Get()->Build(presetType, info->uuid);
        EXPECT_TRUE(summary.IsValid());

        // Live World with WeatherSystem (NOT ticking PIE -> Edit-mode preview works immediately).
        WorldPtr world(World::CreateWorld());
        auto     weather = std::make_unique<WeatherSystem>();
        WeatherConfig config;
        config.initial.cloudCoverage = 0.1f;
        config.initial.snowRate      = 0.f;
        config.daySeconds            = 240.0;
        ASSERT_FALSE(weather->SetConfig(config));
        world->AddSubSystem(Name(WeatherSystem::NAME.data()), weather.release());
        sky::editor::EditorWorldContext::Get()->SetWorld(world.Get(), true);

        auto panel = CreateWeatherPreviewPanelProvider();
        ASSERT_TRUE(sky::editor::EditorPanelProviderRegistry::Get()->Register(panel.get()));
        auto view = panel->CreateView(nullptr);
        ASSERT_NE(view, nullptr);
        panel->Tick(0.016f);
        EXPECT_NEAR(panel->Controls().sampledCloud, 0.1f, 1e-4f);

        // Enqueue an unrelated command to verify preview panel does not steal other callers' completions.
        auto *provider = Interface<IWeatherWorldProvider>::Get()->GetApi();
        ASSERT_NE(provider, nullptr);
        const auto resolved = provider->Resolve(world->GetRuntimeId());
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<IWeatherSession>>(resolved));
        const auto liveSession = std::get<std::shared_ptr<IWeatherSession>>(resolved);
        const auto externalCmd = liveSession->Enqueue({WeatherCommandType::RESUME});
        ASSERT_TRUE(std::holds_alternative<uint64_t>(externalCmd));

        // Scrub time-of-day to 18:00, pause, and enable blizzard preview override layer.
        WeatherPreviewControls next = panel->Controls();
        next.timeOfDayHours         = 18.f;
        next.paused                 = true;
        next.timeScale              = 5.0;
        next.presetAsset            = info->uuid;
        next.transitionSeconds      = 0.0;
        next.previewLayerEnabled    = true;
        next.previewLayerWeight     = 1.f;
        ASSERT_TRUE(panel->ApplyControlEdits(next));

        const auto snapshot = liveSession->AcquireSnapshot();
        ASSERT_NE(snapshot, nullptr);
        EXPECT_TRUE(snapshot->paused);
        EXPECT_NEAR(snapshot->secondsWithinDay, 180.0, 1e-3);
        EXPECT_NEAR(snapshot->state.cloudCoverage, 1.f, 1e-4f);
        EXPECT_NEAR(snapshot->state.snowRate, 0.015f, 1e-5f);
        EXPECT_EQ(panel->Controls().activeLayers, 1u);

        // Clearing preview layer restores base weather cleanly.
        panel->ClearActivePreviewLayer();
        panel->Tick(0.016f);
        const auto afterClear = liveSession->AcquireSnapshot();
        ASSERT_NE(afterClear, nullptr);
        EXPECT_NEAR(afterClear->state.cloudCoverage, 0.1f, 1e-4f);
        EXPECT_NEAR(afterClear->state.snowRate, 0.f, 1e-5f);
        EXPECT_EQ(panel->Controls().activeLayers, 0u);

        // External caller's completion must remain intact (only preview panel's own commands were consumed).
        const auto remaining = liveSession->DrainCompletions();
        ASSERT_EQ(remaining.size(), 1u);
        EXPECT_EQ(remaining.front().id, std::get<uint64_t>(externalCmd));

        view.reset();
        sky::editor::EditorPanelProviderRegistry::Get()->Unregister(WeatherPreviewPanelProvider::PANEL_ID, panel.get());
        sky::editor::EditorWorldContext::Get()->Clear();
        catalog->Reset();
        manager->SetSourceCatalog(nullptr);
        AssetExecutor::Get()->WaitForAll();
    }
    UnregisterWeatherAssetViews();
    UnregisterWeatherWorld();
    std::filesystem::remove_all(root, fsError);
}

TEST(WeatherEditorTest, PreviewPanelViewSurvivesProviderDestructionWithoutUseAfterFree)
{
    auto panel = CreateWeatherPreviewPanelProvider();
    auto view  = panel->CreateView(nullptr);
    ASSERT_NE(view, nullptr);
    view->Arrange({0.f, 0.f, 320.f, 240.f});
    // Destroy provider before its UIElement view (simulating out-of-order module shutdown).
    panel.reset();
    EXPECT_FALSE(view->WantsPointerCapture());
    EXPECT_TRUE(view->GetChildren().empty());
    view->Arrange({0.f, 0.f, 320.f, 240.f});
    view.reset();
}
