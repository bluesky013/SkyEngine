#include <gtest/gtest.h>

#include <content/scene/SceneInterchange.h>
#include <content/scene/SceneStage.h>
#include <usd/UsdSceneExporter.h>
#include <usd/UsdSceneImporter.h>
#include <usd/UsdSceneStage.h>
#include <usd/UsdSchemaExporter.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {
    namespace fs = std::filesystem;

    struct ScopedTempDir {
        fs::path path;
        ScopedTempDir()
        {
            path = fs::temp_directory_path() / ("sky_usd_interchange_" + sky::Uuid::Create().ToString());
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

    std::string ReadAllText(const fs::path &p)
    {
        std::ifstream in(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
} // namespace

namespace sky::usd {

    TEST(UsdSceneInterchangeTest, LayeredExportPreservesSublayersPrefabsAndRoundTripsLosslessly)
    {
        ScopedTempDir tmp;
        const fs::path prefabPath = tmp.path / "prefabs" / "Crate.prefab.world";
        const fs::path scenePath  = tmp.path / "Level.world";

        // 1. Build a native Prefab with a child prim and a PointLight.
        {
            std::unique_ptr<scene::SceneStage> prefab;
            ASSERT_TRUE(scene::SceneStage::CreatePrefab(prefabPath.string(), "Crate", prefab));
            std::string lampPath;
            ASSERT_TRUE(prefab->CreatePrim("/Crate", "Lamp", "Actor", Uuid::Create(), lampPath));
            ASSERT_TRUE(prefab->SetTranslate(lampPath, Vector3{0.0F, 2.0F, 0.0F}));
            scene::SceneValueObject lightFields;
            lightFields["color"]     = scene::SceneValue(scene::SceneValueArray{1.0, 0.8, 0.5});
            lightFields["intensity"] = scene::SceneValue(12.5);
            ASSERT_TRUE(prefab->SetComponentFields(lampPath, "PointLightComponent", lightFields));
            ASSERT_TRUE(prefab->Save());
        }

        // 2. Build a native layered scene with base + lighting sublayers, Camera, DirectLight, SpotLight,
        //    Prefab instance with sparse override, and World config.
        Uuid camId;
        {
            std::unique_ptr<scene::SceneStage> stage;
            ASSERT_TRUE(scene::SceneStage::Create(scenePath.string(), stage, true));

            camId = Uuid::Create();
            std::string camPath;
            ASSERT_TRUE(stage->CreatePrim("/World", "MainCamera", "Actor", camId, camPath));
            ASSERT_TRUE(stage->SetTranslate(camPath, Vector3{1.0F, 2.0F, 3.0F}));
            scene::SceneValueObject camFields;
            camFields["fov"]   = scene::SceneValue(1.04719755); // 60 deg
            camFields["nearZ"] = scene::SceneValue(0.2);
            camFields["farZ"]  = scene::SceneValue(500.0);
            ASSERT_TRUE(stage->SetComponentFields(camPath, "CameraComponent", camFields));

            std::string crateInst;
            ASSERT_TRUE(stage->InstantiatePrefab("prefabs/Crate.prefab.world", "/World", "CrateA", crateInst));

            // Add stronger lighting sublayer with DirectLight + sparse override on CrateA/Lamp.
            ASSERT_TRUE(stage->AddSubLayer("layers/Level/lighting.layer.world", true));
            ASSERT_TRUE(stage->SetEditTargetLayer("layers/Level/lighting.layer.world"));
            std::string sunPath;
            ASSERT_TRUE(stage->CreatePrim("/World", "Sun", "Actor", Uuid::Create(), sunPath));
            scene::SceneValueObject sunFields;
            sunFields["color"]     = scene::SceneValue(scene::SceneValueArray{1.0, 0.95, 0.9});
            sunFields["intensity"] = scene::SceneValue(3.5);
            ASSERT_TRUE(stage->SetComponentFields(sunPath, "DirectLightComponent", sunFields));

            ASSERT_TRUE(stage->SetTranslate(crateInst + "/Lamp", Vector3{0.0F, 5.0F, 0.0F}));
            ASSERT_TRUE(stage->SetWorldConfigEnabled("Physics", true));
            ASSERT_TRUE(stage->Save());
        }

        // 3. Export in LAYERED mode to OpenUSD.
        std::unique_ptr<scene::SceneStage> opened;
        ASSERT_TRUE(scene::SceneStage::Open(scenePath.string(), opened));

        UsdSceneExporter         exporter;
        scene::SceneExportOptions expOpts;
        expOpts.outputPath = (tmp.path / "out_layered" / "Level.usda").string();
        expOpts.mode       = scene::SceneExportMode::LAYERED;

        const auto expRes = exporter.ExportStage(*opened, expOpts);
        ASSERT_TRUE(expRes.ok) << expRes.error;
        EXPECT_GE(expRes.writtenFiles.size(), 4U); // root + base + lighting + prefab
        EXPECT_TRUE(fs::is_regular_file(tmp.path / "out_layered" / "Level.usda"));
        EXPECT_TRUE(fs::is_regular_file(tmp.path / "out_layered" / "layers" / "Level" / "base.usda"));
        EXPECT_TRUE(fs::is_regular_file(tmp.path / "out_layered" / "layers" / "Level" / "lighting.usda"));
        EXPECT_TRUE(fs::is_regular_file(tmp.path / "out_layered" / "prefabs" / "Crate.usda"));

        // Verify the exported USD stage composes identically via OpenUSD!
        std::unique_ptr<UsdSceneStage> composedUsd;
        ASSERT_TRUE(UsdSceneStage::Open(expOpts.outputPath, composedUsd));
        EXPECT_EQ(composedUsd->GetSubLayers().size(), 2U);
        UsdPrimInfo camInfo;
        ASSERT_TRUE(composedUsd->ReadPrim("/World/MainCamera", camInfo));
        EXPECT_TRUE(camInfo.hasCamera);
        EXPECT_NEAR(camInfo.camera.fovY, 60.0F, 0.25F);
        EXPECT_EQ(camInfo.uuid, camId);

        UsdPrimInfo lampInfo;
        ASSERT_TRUE(composedUsd->ReadPrim("/World/CrateA/Lamp", lampInfo));
        EXPECT_TRUE(lampInfo.hasSphereLight);
        EXPECT_FLOAT_EQ(lampInfo.local.translation.y, 5.0F);

        // 4. Round-trip import back into a native layered .world.
        UsdSceneImporter          importer;
        scene::SceneImportOptions impOpts;
        impOpts.inputPath       = expOpts.outputPath;
        impOpts.outputWorldPath = (tmp.path / "reimported" / "Level.world").string();
        const auto impRes       = importer.ImportToLayeredWorld(impOpts);
        ASSERT_TRUE(impRes.ok) << impRes.error;

        std::unique_ptr<scene::SceneStage> reimported;
        ASSERT_TRUE(scene::SceneStage::Open(impOpts.outputWorldPath, reimported));
        scene::ComposedPrim reCam;
        ASSERT_TRUE(reimported->ReadPrim("/World/MainCamera", reCam));
        EXPECT_EQ(reCam.uuid, camId);
        EXPECT_TRUE(reCam.components.contains("CameraComponent"));
        EXPECT_FLOAT_EQ(reCam.transform.local.translation.x, 1.0F);

        scene::ComposedPrim reLamp;
        ASSERT_TRUE(reimported->ReadPrim("/World/CrateA/Lamp", reLamp));
        EXPECT_FLOAT_EQ(reLamp.transform.local.translation.y, 5.0F);
        EXPECT_TRUE(reLamp.components.contains("PointLightComponent"));

        bool physicsEnabled = false;
        EXPECT_TRUE(reimported->IsWorldConfigPresent("Physics", physicsEnabled));
        EXPECT_TRUE(physicsEnabled);
    }

    TEST(UsdSceneInterchangeTest, FlattenedExportAndExternalDccImport)
    {
        ScopedTempDir  tmp;
        const fs::path scenePath = tmp.path / "FlatDemo.world";

        {
            std::unique_ptr<scene::SceneStage> stage;
            ASSERT_TRUE(scene::SceneStage::Create(scenePath.string(), stage, true));
            std::string spotPath;
            ASSERT_TRUE(stage->CreatePrim("/World", "Spot", "Actor", Uuid::Create(), spotPath));
            scene::SceneValueObject spotFields;
            spotFields["color"]          = scene::SceneValue(scene::SceneValueArray{0.4, 0.7, 1.0});
            spotFields["intensity"]      = scene::SceneValue(20.0);
            spotFields["innerConeAngle"] = scene::SceneValue(0.35);
            spotFields["outerConeAngle"] = scene::SceneValue(0.70);
            ASSERT_TRUE(stage->SetComponentFields(spotPath, "SpotLightComponent", spotFields));
            ASSERT_TRUE(stage->Save());
        }

        std::unique_ptr<scene::SceneStage> opened;
        ASSERT_TRUE(scene::SceneStage::Open(scenePath.string(), opened));

        UsdSceneExporter          exporter;
        scene::SceneExportOptions expOpts;
        expOpts.outputPath             = (tmp.path / "flat" / "FlatDemo.usda").string();
        expOpts.mode                   = scene::SceneExportMode::FLATTENED;
        expOpts.exportCustomComponents = false; // simulate pure DCC USD file with zero sky:* attrs!
        const auto expRes              = exporter.ExportStage(*opened, expOpts);
        ASSERT_TRUE(expRes.ok) << expRes.error;
        ASSERT_EQ(expRes.writtenFiles.size(), 1U);

        // Verify SpotLight exported as UsdLuxSphereLight + ShapingAPI.
        const std::string usdText = ReadAllText(expOpts.outputPath);
        EXPECT_NE(usdText.find("SphereLight"), std::string::npos);
        EXPECT_NE(usdText.find("shaping:cone:angle"), std::string::npos);

        // Re-import pure DCC USD (without sky:comp:*) and verify SpotLightComponent is reconstructed!
        UsdSceneImporter          importer;
        scene::SceneImportOptions impOpts;
        impOpts.inputPath       = expOpts.outputPath;
        impOpts.outputWorldPath = (tmp.path / "from_dcc" / "Imported.world").string();
        const auto impRes       = importer.ImportToLayeredWorld(impOpts);
        ASSERT_TRUE(impRes.ok) << impRes.error;

        std::unique_ptr<scene::SceneStage> imported;
        ASSERT_TRUE(scene::SceneStage::Open(impOpts.outputWorldPath, imported));
        scene::ComposedPrim spotPrim;
        ASSERT_TRUE(imported->ReadPrim("/World/Spot", spotPrim));
        EXPECT_TRUE(spotPrim.components.contains("SpotLightComponent"));
    }

} // namespace sky::usd
