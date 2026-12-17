#include <gtest/gtest.h>

#include <usd/UsdSceneStage.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {
    namespace fs = std::filesystem;

    std::string ReadTextFile(const fs::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
} // namespace

namespace sky::usd {

    class UsdSceneStageExportTest : public ::testing::Test {
    protected:
        void SetUp() override
        {
            root = fs::temp_directory_path() / ("sky_usd_export_core_" + Uuid::Create().ToString());
            std::error_code ec;
            fs::remove_all(root, ec);
            fs::create_directories(root, ec);
        }

        void TearDown() override
        {
            std::error_code ec;
            fs::remove_all(root, ec);
        }

        fs::path root;
    };

    TEST_F(UsdSceneStageExportTest, AssemblyRootComposesSublayersAndPrefabReference)
    {
        // Standalone prefab asset layer must not contain a stray /World prim.
        const fs::path                 prefabFile = root / "prefabs/crate.usda";
        std::unique_ptr<UsdSceneStage> prefabStage;
        ASSERT_TRUE(UsdSceneStage::CreateAssetLayer(prefabFile.string(), "/Crate", prefabStage));
        ASSERT_TRUE(prefabStage->DefinePrimAtPath("/Crate", "Xform", false));
        ASSERT_TRUE(prefabStage->DefinePrimAtPath("/Crate/Lamp", "SphereLight", false));
        ASSERT_TRUE(prefabStage->SetTranslate("/Crate/Lamp", Vector3{0.0F, 2.0F, 0.0F}));
        UsdSphereLightData lamp;
        lamp.color     = {1.0F, 0.85F, 0.6F};
        lamp.intensity = 15.0F;
        ASSERT_TRUE(prefabStage->SetSphereLight("/Crate/Lamp", lamp));
        ASSERT_TRUE(prefabStage->Save());

        const std::string prefabText = ReadTextFile(prefabFile);
        EXPECT_EQ(prefabText.find("def Xform \"World\""), std::string::npos);

        // Base sublayer defines World, Camera, and a Prefab reference.
        const fs::path                 baseFile = root / "layers/base.usda";
        std::unique_ptr<UsdSceneStage> baseStage;
        ASSERT_TRUE(UsdSceneStage::CreateSubLayerFile(baseFile.string(), baseStage));
        ASSERT_TRUE(baseStage->DefinePrimAtPath("/World", "Xform", false));
        ASSERT_TRUE(baseStage->DefinePrimAtPath("/World/MainCam", "Camera", false));
        ASSERT_TRUE(baseStage->SetTranslate("/World/MainCam", Vector3{1.0F, 2.0F, 3.0F}));
        UsdCameraData cam;
        cam.fovY      = 60.0F;
        cam.nearPlane = 0.2F;
        cam.farPlane  = 500.0F;
        ASSERT_TRUE(baseStage->SetCamera("/World/MainCam", cam));
        ASSERT_TRUE(baseStage->DefinePrimAtPath("/World/CrateA", "Xform", false));
        ASSERT_TRUE(baseStage->AddReference("/World/CrateA", "../prefabs/crate.usda", "/Crate"));
        ASSERT_TRUE(baseStage->Save());

        // Stronger lighting sublayer overrides Lamp position and adds DistantLight + SpotLight.
        const fs::path                 lightFile = root / "layers/lighting.usda";
        std::unique_ptr<UsdSceneStage> lightStage;
        ASSERT_TRUE(UsdSceneStage::CreateSubLayerFile(lightFile.string(), lightStage));
        ASSERT_TRUE(lightStage->DefinePrimAtPath("/World", "Xform", true));
        ASSERT_TRUE(lightStage->DefinePrimAtPath("/World/CrateA", "", true));
        ASSERT_TRUE(lightStage->DefinePrimAtPath("/World/CrateA/Lamp", "", true));
        ASSERT_TRUE(lightStage->SetTranslate("/World/CrateA/Lamp", Vector3{0.0F, 5.0F, 0.0F}));
        ASSERT_TRUE(lightStage->DefinePrimAtPath("/World/Sun", "DistantLight", false));
        UsdDistantLightData sun;
        sun.color     = {1.0F, 0.95F, 0.9F};
        sun.intensity = 3.5F;
        ASSERT_TRUE(lightStage->SetDistantLight("/World/Sun", sun));
        ASSERT_TRUE(lightStage->DefinePrimAtPath("/World/Spot", "SphereLight", false));
        UsdSphereLightData spot;
        spot.color        = {0.8F, 0.9F, 1.0F};
        spot.intensity    = 20.0F;
        spot.hasShaping   = true;
        spot.coneAngleDeg = 35.0F;
        spot.coneSoftness = 0.5F;
        ASSERT_TRUE(lightStage->SetSphereLight("/World/Spot", spot));
        ASSERT_TRUE(lightStage->Save());

        // Assembly root stitches lighting (stronger) over base (weaker).
        const fs::path                 rootFile = root / "scene.usda";
        std::unique_ptr<UsdSceneStage> rootStage;
        ASSERT_TRUE(UsdSceneStage::CreateAssemblyRoot(rootFile.string(), "/World", {"layers/lighting.usda", "layers/base.usda"}, rootStage));

        // Open composed stage read-only to verify OpenUSD LIVRPS composition.
        std::unique_ptr<UsdSceneStage> composed;
        ASSERT_TRUE(UsdSceneStage::OpenReadOnly(rootFile.string(), composed));
        const auto prims = composed->CollectPrims();

        bool foundCam  = false;
        bool foundSun  = false;
        bool foundSpot = false;
        bool foundLamp = false;
        for (const auto &p : prims) {
            if (p.path == "/World/MainCam") {
                foundCam = true;
                EXPECT_TRUE(p.hasCamera);
                EXPECT_NEAR(p.camera.fovY, 60.0F, 0.1F);
                EXPECT_NEAR(p.local.translation.x, 1.0F, 1e-4F);
            } else if (p.path == "/World/Sun") {
                foundSun = true;
                EXPECT_TRUE(p.hasDistantLight);
                EXPECT_FLOAT_EQ(p.distantLight.intensity, 3.5F);
            } else if (p.path == "/World/Spot") {
                foundSpot = true;
                EXPECT_TRUE(p.hasSphereLight);
                EXPECT_TRUE(p.sphereLight.hasShaping);
                EXPECT_NEAR(p.sphereLight.coneAngleDeg, 35.0F, 1e-3F);
            } else if (p.path == "/World/CrateA/Lamp") {
                foundLamp = true;
                EXPECT_TRUE(p.hasSphereLight);
                EXPECT_NEAR(p.local.translation.y, 5.0F, 1e-4F);
            }
        }
        EXPECT_TRUE(foundCam);
        EXPECT_TRUE(foundSun);
        EXPECT_TRUE(foundSpot);
        EXPECT_TRUE(foundLamp);
    }

    TEST_F(UsdSceneStageExportTest, WritesStandardMeshPreviewMaterialSubsetsAndSkeleton)
    {
        const fs::path                 assetFile = root / "character.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::CreateAssetLayer(assetFile.string(), "/Rig", stage));

        ASSERT_TRUE(stage->DefinePrimAtPath("/Rig", "SkelRoot", false));
        ASSERT_TRUE(stage->EnsureScope("/Rig/_Materials"));

        UsdPreviewMaterialData mat;
        mat.diffuseColor       = {0.4F, 0.6F, 0.8F};
        mat.roughness          = 0.35F;
        mat.metallic           = 0.25F;
        mat.diffuseTexturePath = "textures/albedo.png";
        ASSERT_TRUE(stage->WritePreviewMaterial("/Rig/_Materials/BodyMat", mat));

        std::vector<std::string> joints{"Root", "Root/Spine"};
        std::vector<Transform>   binds(2, Transform::GetIdentity());
        binds[1].translation = {0.0F, 1.0F, 0.0F};
        ASSERT_TRUE(stage->WriteSkeleton("/Rig/Skeleton", joints, binds, binds));

        UsdMeshGeometryData mesh;
        mesh.points            = {{0.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}};
        mesh.faceVertexCounts  = {3};
        mesh.faceVertexIndices = {0, 1, 2};
        mesh.normals           = {{0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 1.0F}};
        mesh.uvs               = {{0.0F, 0.0F}, {1.0F, 0.0F}, {0.0F, 1.0F}};
        mesh.defaultMaterialPath = "/Rig/_Materials/BodyMat";
        mesh.subsets.push_back({"front", {0}, "/Rig/_Materials/BodyMat"});
        mesh.jointIndices = {0, 1, 0, 1, 0, 1};
        mesh.jointWeights = {1.0F, 0.0F, 0.5F, 0.5F, 0.0F, 1.0F};
        mesh.skeletonPath = "/Rig/Skeleton";
        ASSERT_TRUE(stage->WriteMesh("/Rig/BodyMesh", mesh));
        ASSERT_TRUE(stage->Save());

        const std::string usda = ReadTextFile(assetFile);
        EXPECT_EQ(usda.find("def Xform \"World\""), std::string::npos);
        EXPECT_NE(usda.find("def Mesh \"BodyMesh\""), std::string::npos);
        EXPECT_NE(usda.find("UsdPreviewSurface"), std::string::npos);
        EXPECT_NE(usda.find("UsdUVTexture"), std::string::npos);
        EXPECT_NE(usda.find("def Skeleton \"Skeleton\""), std::string::npos);
        EXPECT_NE(usda.find("def GeomSubset \"front\""), std::string::npos);
        EXPECT_NE(usda.find("material:binding"), std::string::npos);
    }

} // namespace sky::usd
