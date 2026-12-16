#include <gtest/gtest.h>

#include <content/scene/SceneInterchange.h>
#include <content/scene/SceneStage.h>
#include <usd/UsdSceneExporter.h>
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
            path = fs::temp_directory_path() / ("sky_usd_exporter_" + sky::Uuid::Create().ToString());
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

    TEST(UsdSceneExporterTest, LayeredExportPreservesSublayersPrefabsAndStandardDccSchemas)
    {
        ScopedTempDir  tmp;
        const fs::path prefabPath = tmp.path / "prefabs" / "Crate.prefab.world";
        const fs::path scenePath  = tmp.path / "Level.world";

        // 1. Build a native Prefab with a child PointLight.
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

        // 2. Build a native layered scene with base + lighting sublayers, Camera, DirectLight, Prefab instance + sparse override.
        {
            std::unique_ptr<scene::SceneStage> stage;
            ASSERT_TRUE(scene::SceneStage::Create(scenePath.string(), stage, true));

            std::string camPath;
            ASSERT_TRUE(stage->CreatePrim("/World", "MainCamera", "Actor", Uuid::Create(), camPath));
            ASSERT_TRUE(stage->SetTranslate(camPath, Vector3{1.0F, 2.0F, 3.0F}));
            scene::SceneValueObject camFields;
            camFields["fov"]   = scene::SceneValue(1.04719755);
            camFields["nearZ"] = scene::SceneValue(0.2);
            camFields["farZ"]  = scene::SceneValue(500.0);
            ASSERT_TRUE(stage->SetComponentFields(camPath, "CameraComponent", camFields));

            std::string crateInst;
            ASSERT_TRUE(stage->InstantiatePrefab("/World", "CrateA", "../../prefabs/Crate.prefab.world", "/Crate", Uuid::Create(), crateInst));

            ASSERT_TRUE(stage->AddSubLayer("layers/Level/lighting.layer.world", true));
            ASSERT_TRUE(stage->SetEditTargetLayer("layers/Level/lighting.layer.world"));
            std::string sunPath;
            ASSERT_TRUE(stage->CreatePrim("/World", "Sun", "Actor", Uuid::Create(), sunPath));
            scene::SceneValueObject sunFields;
            sunFields["color"]     = scene::SceneValue(scene::SceneValueArray{1.0, 0.95, 0.9});
            sunFields["intensity"] = scene::SceneValue(3.5);
            ASSERT_TRUE(stage->SetComponentFields(sunPath, "DirectLightComponent", sunFields));

            ASSERT_TRUE(stage->SetTranslate(crateInst + "/Lamp", Vector3{0.0F, 5.0F, 0.0F}));
            ASSERT_TRUE(stage->Save());
        }

        // 3. Export in LAYERED mode (default exportCustomComponents=false -> clean DCC USD).
        std::unique_ptr<scene::SceneStage> opened;
        ASSERT_TRUE(scene::SceneStage::Open(scenePath.string(), opened));

        UsdSceneExporter          exporter;
        scene::SceneExportOptions expOpts;
        expOpts.outputPath = (tmp.path / "out_layered" / "Level.usda").string();
        expOpts.mode       = scene::SceneExportMode::LAYERED;

        const auto expRes = exporter.ExportStage(*opened, expOpts);
        ASSERT_TRUE(expRes.ok) << expRes.error;
        EXPECT_GE(expRes.writtenFiles.size(), 4U);
        EXPECT_TRUE(fs::is_regular_file(tmp.path / "out_layered" / "Level.usda"));
        EXPECT_TRUE(fs::is_regular_file(tmp.path / "out_layered" / "layers" / "Level" / "base.usda"));
        EXPECT_TRUE(fs::is_regular_file(tmp.path / "out_layered" / "layers" / "Level" / "lighting.usda"));
        EXPECT_TRUE(fs::is_regular_file(tmp.path / "out_layered" / "prefabs" / "Crate.usda"));

        // Default DCC export omits engine-private sky:comp:* attributes and stray /World inside prefab layers.
        const std::string baseUsda   = ReadAllText(tmp.path / "out_layered" / "layers" / "Level" / "base.usda");
        const std::string prefabUsda = ReadAllText(tmp.path / "out_layered" / "prefabs" / "Crate.usda");
        EXPECT_EQ(baseUsda.find("sky:comp:"), std::string::npos);
        EXPECT_EQ(prefabUsda.find("def Xform \"World\""), std::string::npos);

        // Verify the exported layered USD stage composes identically via OpenUSD!
        std::unique_ptr<UsdSceneStage> composedUsd;
        ASSERT_TRUE(UsdSceneStage::OpenReadOnly(expOpts.outputPath, composedUsd));
        const auto usdPrims = composedUsd->CollectPrims();

        bool foundCam  = false;
        bool foundSun  = false;
        bool foundLamp = false;
        for (const auto &p : usdPrims) {
            if (p.path == "/World/MainCamera") {
                foundCam = true;
                EXPECT_TRUE(p.hasCamera);
                EXPECT_NEAR(p.camera.fovY, 60.0F, 0.2F);
                EXPECT_NEAR(p.local.translation.x, 1.0F, 1e-4F);
            } else if (p.path == "/World/Sun") {
                foundSun = true;
                EXPECT_TRUE(p.hasDistantLight);
                EXPECT_FLOAT_EQ(p.distantLight.intensity, 3.5F);
            } else if (p.path == "/World/CrateA/Lamp") {
                foundLamp = true;
                EXPECT_TRUE(p.hasSphereLight);
                EXPECT_FLOAT_EQ(p.sphereLight.intensity, 12.5F);
                EXPECT_NEAR(p.local.translation.y, 5.0F, 1e-4F);
            }
        }
        EXPECT_TRUE(foundCam);
        EXPECT_TRUE(foundSun);
        EXPECT_TRUE(foundLamp);
    }

    TEST(UsdSceneExporterTest, FlattenedExportAndOptInCustomComponents)
    {
        ScopedTempDir  tmp;
        const fs::path scenePath = tmp.path / "Simple.world";

        std::unique_ptr<scene::SceneStage> stage;
        ASSERT_TRUE(scene::SceneStage::Create(scenePath.string(), stage, true));
        std::string spotPath;
        ASSERT_TRUE(stage->CreatePrim("/World", "HeroSpot", "Actor", Uuid::Create(), spotPath));
        scene::SceneValueObject spotFields;
        spotFields["color"]          = scene::SceneValue(scene::SceneValueArray{0.8, 0.9, 1.0});
        spotFields["intensity"]      = scene::SceneValue(25.0);
        spotFields["innerConeAngle"] = scene::SceneValue(0.35);
        spotFields["outerConeAngle"] = scene::SceneValue(0.70);
        ASSERT_TRUE(stage->SetComponentFields(spotPath, "SpotLightComponent", spotFields));
        ASSERT_TRUE(stage->Save());

        UsdSceneExporter          exporter;
        scene::SceneExportOptions opts;
        opts.outputPath             = (tmp.path / "out_flat" / "Simple_flat.usda").string();
        opts.mode                   = scene::SceneExportMode::FLATTENED;
        opts.exportCustomComponents = true;

        const auto res = exporter.ExportStage(*stage, opts);
        ASSERT_TRUE(res.ok) << res.error;
        ASSERT_EQ(res.writtenFiles.size(), 1U);

        const std::string usdaText = ReadAllText(opts.outputPath);
        EXPECT_NE(usdaText.find("SphereLight"), std::string::npos);
        EXPECT_NE(usdaText.find("ShapingAPI"), std::string::npos);
        EXPECT_NE(usdaText.find("sky:comp:SpotLightComponent"), std::string::npos);

        std::unique_ptr<UsdSceneStage> openedUsd;
        ASSERT_TRUE(UsdSceneStage::OpenReadOnly(opts.outputPath, openedUsd));
        const auto prims = openedUsd->CollectPrims();
        bool       found = false;
        for (const auto &p : prims) {
            if (p.path == "/World/HeroSpot") {
                found = true;
                EXPECT_TRUE(p.hasSphereLight);
                EXPECT_TRUE(p.sphereLight.hasShaping);
                EXPECT_FLOAT_EQ(p.sphereLight.intensity, 25.0F);
            }
        }
        EXPECT_TRUE(found);
    }

} // namespace sky::usd
