#include "ComplexFixture.h"
#include <aurora/adaptor/components/AuroraComponentData.h>
#include <core/file/FileSystem.h>
#include <core/hash/Fnv1a.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <content/assets/WorldAsset.h>
#include <gtest/gtest.h>
#include <usd/UsdComponentAdapter.h>
#include <usd/UsdReflectionBridge.h>
#include <usd/UsdSceneBuilder.h>
#include <usd/UsdSceneStage.h>
#include <usd/UsdWorldCompiler.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>

namespace {
    namespace fs = std::filesystem;
    using namespace sky;
    using namespace sky::usd;

    class UsdSceneBuilderTest : public testing::Test {
    protected:
        void SetUp() override
        {
            root = fs::temp_directory_path() / ("sky-usd-builder-test-" + Uuid::Create().ToString());
            ASSERT_TRUE(fs::create_directories(root / "assets"));
            ASSERT_TRUE(fs::create_directories(root / "products/common"));
            UsdComponentAdapterRegistry::Get()->EnsureBuiltinAdapters();
        }
        void TearDown() override
        {
            AssetManager::Get()->ResetRuntimeState();
            AssetDataBase::Get()->Reset();
            AssetDataBase::Get()->SetWorkSpaceFs({});
            std::error_code ec;
            fs::remove_all(root, ec);
        }
        fs::path root;
    };

    TEST_F(UsdSceneBuilderTest, CooksLayeredUsdaFiltersSublayersTracksFingerprintAndLoadsProductsOnly)
    {
        const fs::path                scenePath = root / "assets/level.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        const Uuid  spinnerId = Uuid::Create();
        std::string spinnerPath;
        ASSERT_TRUE(stage->CreatePrim("", "Spinner", "Xform", spinnerId, spinnerPath));
        Transform t;
        t.translation = {4.0F, 5.0F, 6.0F};
        ASSERT_TRUE(stage->SetTransform(spinnerPath, t));
        ASSERT_TRUE(stage->SetAttribute(spinnerPath, "sky:comp:SimpleRotateComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(spinnerPath, "sky:comp:SimpleRotateComponent:Speed", 2.0F));
        // Enum serialization by symbolic name (SkeletalPoseMode::SameActorAnimation).
        ASSERT_TRUE(stage->SetAttribute(spinnerPath, "sky:comp:SkeletalMeshComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(spinnerPath, "sky:comp:SkeletalMeshComponent:pose", std::string("SameActorAnimation")));
        ASSERT_TRUE(stage->Save());

        // Second user/agent overrides Speed in a stronger sublayer over layers/level/base.usda.
        ASSERT_TRUE(stage->AddSubLayer("layers/level/gameplay.usda", true));
        ASSERT_TRUE(stage->SetEditTargetLayer("layers/level/gameplay.usda"));
        ASSERT_TRUE(stage->SetAttribute(spinnerPath, "sky:comp:SimpleRotateComponent:Speed", 7.5F));
        ASSERT_TRUE(stage->Save());

        // Register UsdSceneBuilder (owned by AssetBuilderManager until UnRegisterBuilder) so AssetDataBase::Load filters sublayers.
        auto *builder    = new UsdSceneBuilder();
        auto *builderMgr = AssetBuilderManager::Get();
        builderMgr->RegisterBuilder(builder);

        const NativeFileSystemPtr projectFs = new NativeFileSystem(FilePath(root.string()));
        const auto                assetsFs  = projectFs->CreateSubSystem("assets", false);
        AssetDataBase::Get()->SetWorkSpaceFs(assetsFs);
        ASSERT_TRUE(AssetDataBase::Get()->Load().Succeeded());

        // Only the root assembly scene (level.usda) is registered as a World source; sublayers are skipped.
        const auto worlds = AssetDataBase::Get()->Gather(AssetTraits<World>::ASSET_TYPE);
        ASSERT_EQ(worlds.size(), 1u);
        const auto source = worlds[0];
        EXPECT_EQ(source->path.GetStr(), "level.usda");

        // Modifying ONLY a sublayer must change PrepareRequest's inputFingerprint for incremental cook!
        AssetBuildRequest reqBefore;
        ASSERT_TRUE(builderMgr->PrepareRequest(source->uuid, "common", reqBefore));
        ASSERT_TRUE(stage->SetAttribute(spinnerPath, "sky:comp:SimpleRotateComponent:Speed", 8.25F));
        ASSERT_TRUE(stage->SaveEditLayer());
        AssetBuildRequest reqAfter;
        ASSERT_TRUE(builderMgr->PrepareRequest(source->uuid, "common", reqAfter));
        EXPECT_NE(reqBefore.inputFingerprint, reqAfter.inputFingerprint);

        auto *manager = AssetManager::Get();
        manager->SetWorkFileSystem(projectFs);
        manager->SetSourceCatalog(AssetDataBase::Get());
        ASSERT_TRUE(manager->EnsureAssetProductBundle(new NativeFileSystem(FilePath((root / "products/common").string())), "common"));

        AssetBuildResult buildResult;
        builder->Request(reqAfter, buildResult);
        builderMgr->UnRegisterBuilder(builder);
        ASSERT_EQ(buildResult.retCode, AssetBuildRetCode::SUCCESS) << buildResult.error;

        // Runtime ProductsOnly load (zero USD, detached source catalog).
        manager->SetSourceCatalog(nullptr);
        const auto loaded = manager->LoadAsset<World>(source->uuid, AssetLoadPolicy::ProductsOnly);
        ASSERT_NE(loaded, nullptr);
        loaded->BlockUntilLoaded();
        ASSERT_TRUE(loaded->IsLoaded());

        WorldCookInput decoded;
        std::string    error;
        ASSERT_TRUE(DecodeWorldData(loaded->Data(), decoded, error)) << error;
        ASSERT_EQ(decoded.actors.size(), 1u);
        bool sawSkeletal = false;
        for (const auto &comp : decoded.actors[0].components) {
            if (comp.componentType == Uuid::CreateWithSeed(Fnv1a32("SkeletalMeshComponent"))) {
                const auto *sk = comp.persistentData.GetAsConst<aurora::SkeletalMeshComponentData>();
                ASSERT_NE(sk, nullptr);
                EXPECT_EQ(sk->pose, aurora::SkeletalPoseMode::SameActorAnimation);
                sawSkeletal = true;
            }
        }
        EXPECT_TRUE(sawSkeletal);

        // Verify SimpleRotateComponent speed came from stronger sublayer (8.25).
        bool sawRotate = false;
        for (const auto &comp : decoded.actors[0].components) {
            if (comp.componentType == TypeInfo<SimpleRotateComponent>::RegisteredId()) {
                const auto *rot = comp.persistentData.GetAsConst<SimpleRotateData>();
                ASSERT_NE(rot, nullptr);
                EXPECT_FLOAT_EQ(rot->speed, 8.25F);
                sawRotate = true;
            }
        }
        EXPECT_TRUE(sawRotate);
    }

    TEST_F(UsdSceneBuilderTest, RejectsUnknownComponentAndUnresolvedAssetReferences)
    {
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::CreateInMemory("strict.usda", stage));
        std::string primPath;
        ASSERT_TRUE(stage->CreatePrim("", "Broken", "Xform", Uuid::Create(), primPath));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:comp:NonExistentPluginComponent:present", true));

        WorldAssetData cooked;
        std::string    error;
        EXPECT_FALSE(CompileUsdStageToWorld(*stage, cooked, error));
        EXPECT_NE(error.find("NonExistentPluginComponent"), std::string::npos);

        // Clear unknown component and test unresolved mesh asset path fails explicitly.
        ASSERT_TRUE(stage->ClearAttribute(primPath, "sky:comp:NonExistentPluginComponent:present"));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:comp:StaticMeshComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:comp:StaticMeshComponent:mesh", UsdAssetPath{"meshes/missing.mesh"}));
        error.clear();
        EXPECT_FALSE(CompileUsdStageToWorld(*stage, cooked, error));
        EXPECT_FALSE(error.empty());
    }

    TEST_F(UsdSceneBuilderTest, MultiComponentCameraDirectLightRoundTripAndAdapterEdits)
    {
        const Uuid camType   = ResolveComponentTypeByName("CameraComponent");
        const Uuid lightType = ResolveComponentTypeByName("DirectLightComponent");
        const Uuid trType    = ResolveComponentTypeByName("TransformComponent");

        WorldCookInput input;
        WorldCookActor hero;
        hero.uuid = Uuid::Create();
        hero.name = "HeroRig";
        hero.components.push_back({trType, Any(TransformData{})});
        aurora::CameraComponentData camData;
        camData.fov   = 1.0F;
        camData.nearZ = 0.25F;
        camData.farZ  = 500.0F;
        hero.components.push_back({camType, Any(camData)});
        aurora::DirectLightData lightData;
        lightData.color      = {0.9F, 0.8F, 0.7F};
        lightData.intensity  = 4.5F;
        lightData.castShadow = false;
        hero.components.push_back({lightType, Any(lightData)});
        input.actors.push_back(std::move(hero));

        WorldAssetData cooked;
        std::string    error;
        ASSERT_TRUE(CookWorldData(input, cooked, error)) << error;

        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::CreateInMemory("multicomp.usda", stage));
        ASSERT_TRUE(ExportWorldAssetToUsd(cooked, *stage, error)) << error;

        // Edit Camera.fov via unified CameraAdapter and DirectLight.intensity via DirectLightAdapter.
        const auto *camAdapter   = UsdComponentAdapterRegistry::Get()->FindByName("CameraComponent");
        const auto *lightAdapter = UsdComponentAdapterRegistry::Get()->FindByName("DirectLightComponent");
        ASSERT_NE(camAdapter, nullptr);
        ASSERT_NE(lightAdapter, nullptr);
        ASSERT_TRUE(camAdapter->EditProperty(*stage, "/World/HeroRig", "fov", Any(1.25F), error)) << error;
        ASSERT_TRUE(lightAdapter->EditProperty(*stage, "/World/HeroRig", "intensity", Any(6.0F), error)) << error;

        WorldAssetData recompiled;
        ASSERT_TRUE(CompileUsdStageToWorld(*stage, recompiled, error)) << error;
        WorldCookInput decoded;
        ASSERT_TRUE(DecodeWorldData(recompiled, decoded, error)) << error;
        ASSERT_EQ(decoded.actors.size(), 1u);

        bool sawCam = false, sawLight = false;
        for (const auto &comp : decoded.actors[0].components) {
            if (comp.componentType == camType) {
                const auto *c = comp.persistentData.GetAsConst<aurora::CameraComponentData>();
                ASSERT_NE(c, nullptr);
                EXPECT_NEAR(c->fov, 1.25F, 1e-3F);
                EXPECT_NEAR(c->nearZ, 0.25F, 1e-3F);
                EXPECT_NEAR(c->farZ, 500.0F, 1e-3F);
                sawCam = true;
            } else if (comp.componentType == lightType) {
                const auto *l = comp.persistentData.GetAsConst<aurora::DirectLightData>();
                ASSERT_NE(l, nullptr);
                EXPECT_NEAR(l->intensity, 6.0F, 1e-3F);
                EXPECT_FALSE(l->castShadow);
                sawLight = true;
            }
        }
        EXPECT_TRUE(sawCam);
        EXPECT_TRUE(sawLight);
    }

    TEST_F(UsdSceneBuilderTest, WorldAssetRoundTripsThroughReadableUsda)
    {
        WorldPtr sourceWorld = World::CreateWorld();
        auto    *parent      = sourceWorld->CreateActor("Parent");
        auto    *child       = sourceWorld->CreateActor("Child");
        child->GetComponent<TransformComponent>()->SetParent(parent->GetComponent<TransformComponent>());
        child->GetComponent<TransformComponent>()->SetLocalTranslation({1.0F, 2.0F, 3.0F});
        auto *rot = child->AddComponent<SimpleRotateComponent>();
        rot->SetSpeed(4.25F);

        WorldAssetData captured;
        std::string    error;
        ASSERT_TRUE(CaptureWorldAsset(*sourceWorld, captured, error)) << error;

        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::CreateInMemory("roundtrip.usda", stage));
        ASSERT_TRUE(ExportWorldAssetToUsd(captured, *stage, error)) << error;

        WorldAssetData recompiled;
        ASSERT_TRUE(CompileUsdStageToWorld(*stage, recompiled, error)) << error;

        WorldPtr instantiated;
        ASSERT_TRUE(InstantiateWorldAsset(recompiled, instantiated, error)) << error;
        auto *restoredChild = instantiated->GetActorByUuid(child->GetUuid());
        ASSERT_NE(restoredChild, nullptr);
        ASSERT_NE(restoredChild->GetComponent<TransformComponent>()->GetParent(), nullptr);
        EXPECT_EQ(restoredChild->GetComponent<TransformComponent>()->GetParent()->GetActor()->GetUuid(), parent->GetUuid());
        EXPECT_NEAR(restoredChild->GetComponent<TransformComponent>()->GetLocalTranslation().z, 3.0F, 1e-4F);
        ASSERT_NE(restoredChild->GetComponent<SimpleRotateComponent>(), nullptr);
        EXPECT_FLOAT_EQ(restoredChild->GetComponent<SimpleRotateComponent>()->GetData().speed, 4.25F);
    }

    TEST_F(UsdSceneBuilderTest, CrossLayerUuidAssetOverrideUsesUniformAssetTypeAndDeduplicatesRoots)
    {
        const fs::path                 scenePath = root / "assets/uuid_layers.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        // Two actors referencing the same mesh UUID must deduplicate roots cleanly.
        const Uuid  meshId = Uuid::Create();
        std::string aPath, bPath;
        ASSERT_TRUE(stage->CreatePrim("", "MeshA", "Xform", Uuid::Create(), aPath));
        ASSERT_TRUE(stage->CreatePrim("", "MeshB", "Xform", Uuid::Create(), bPath));

        aurora::StaticMeshComponentData meshData;
        meshData.mesh = meshId;
        std::string error;
        ASSERT_TRUE(WriteGenericComponentToUsd(*stage, aPath, "StaticMeshComponent", Any(meshData), false, error)) << error;
        ASSERT_TRUE(WriteGenericComponentToUsd(*stage, bPath, "StaticMeshComponent", Any(meshData), false, error)) << error;

        // Stronger sublayer overrides mesh UUID to empty (UsdAssetPath{}) without type mismatch.
        ASSERT_TRUE(stage->AddSubLayer("layers/uuid_layers/override.usda", true));
        ASSERT_TRUE(stage->SetEditTargetLayer("layers/uuid_layers/override.usda"));
        aurora::StaticMeshComponentData emptyData;
        ASSERT_TRUE(WriteGenericComponentToUsd(*stage, aPath, "StaticMeshComponent", Any(emptyData), false, error)) << error;

        WorldAssetData cooked;
        ASSERT_TRUE(CompileUsdStageToWorld(*stage, cooked, error)) << error;
        EXPECT_EQ(cooked.roots.size(), 1u);
        EXPECT_EQ(cooked.roots[0].uuid, meshId);

        // Non-bool presence flag and duplicate sky:uuid must fail compilation strictly.
        ASSERT_TRUE(stage->SetAttribute(bPath, "sky:comp:SimpleRotateComponent:present", std::string("false")));
        EXPECT_FALSE(CompileUsdStageToWorld(*stage, cooked, error));
        ASSERT_TRUE(stage->ClearAttribute(bPath, "sky:comp:SimpleRotateComponent:present"));

        const float nan = std::numeric_limits<float>::quiet_NaN();
        const auto *cam = UsdComponentAdapterRegistry::Get()->FindByName("CameraComponent");
        const auto *lt  = UsdComponentAdapterRegistry::Get()->FindByName("DirectLightComponent");
        ASSERT_NE(cam, nullptr);
        ASSERT_NE(lt, nullptr);
        EXPECT_FALSE(cam->EditProperty(*stage, aPath, "fov", Any(nan), error));
        EXPECT_FALSE(lt->EditProperty(*stage, aPath, "intensity", Any(-5.0F), error));
    }

    TEST_F(UsdSceneBuilderTest, RoundTripsUuidEnumNarrowStructSequencesAndCrossLayerShrink)
    {
        const fs::path                 scenePath = root / "assets/complex.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        std::string primPath;
        ASSERT_TRUE(stage->CreatePrim("", "PathActor", "Xform", Uuid::Create(), primPath));

        using namespace sky::usd::test_fixture;
        const Uuid matA = Uuid::Create();
        const Uuid matB = Uuid::Create();

        ComplexFixtureData initial;
        initial.bounds       = {3.5F, {1.0F, 2.0F, 3.0F}};
        initial.materials    = {matA, matB};
        initial.modes        = {WaypointMode::LINEAR, WaypointMode::STEP};
        initial.channels     = {0, 128, 255};
        initial.palette      = {Color{1.0F, 0.5F, 0.25F, 1.0F}};
        initial.flags        = {true, false, true};
        initial.weights      = {Vector4{0.2F, 0.3F, 0.4F, 0.1F}};
        initial.orientations = {Quaternion(1.0F, 0.0F, 0.0F, 0.0F)};
        initial.timestamps   = {0.0, 1.5, 4.25};
        initial.waypoints    = {
            {"Start", {0.0F, 0.0F, 0.0F}, WaypointMode::LINEAR},
            {"Mid", {5.0F, 1.0F, 0.0F}, WaypointMode::SMOOTH},
            {"End", {10.0F, 0.0F, 0.0F}, WaypointMode::STEP},
        };

        std::string error;
        ASSERT_TRUE(WriteGenericComponentToUsd(*stage, primPath, "ComplexFixtureComponent", Any(initial), false, error)) << error;
        ASSERT_TRUE(stage->Save());

        WorldAssetData cooked;
        ASSERT_TRUE(CompileUsdStageToWorld(*stage, cooked, error)) << error;
        EXPECT_EQ(cooked.roots.size(), 2u);

        WorldPtr world;
        ASSERT_TRUE(InstantiateWorldAsset(cooked, world, error)) << error;
        ASSERT_EQ(world->GetActors().size(), 1u);
        const auto *comp = world->GetActors()[0]->GetComponent<ComplexFixtureComponent>();
        ASSERT_NE(comp, nullptr);
        EXPECT_FLOAT_EQ(comp->GetBounds().radius, 3.5F);
        EXPECT_FLOAT_EQ(comp->GetBounds().center.y, 2.0F);
        ASSERT_EQ(comp->GetMaterials().size(), 2u);
        EXPECT_EQ(comp->GetMaterials()[0], matA);
        EXPECT_EQ(comp->GetMaterials()[1], matB);
        EXPECT_EQ(comp->GetModes(), initial.modes);
        EXPECT_EQ(comp->GetChannels(), initial.channels);
        ASSERT_EQ(comp->GetPalette().size(), 1u);
        EXPECT_FLOAT_EQ(comp->GetPalette()[0].g, 0.5F);
        EXPECT_EQ(comp->GetFlags(), initial.flags);
        ASSERT_EQ(comp->GetWeights().size(), 1u);
        EXPECT_FLOAT_EQ(comp->GetWeights()[0].z, 0.4F);
        ASSERT_EQ(comp->GetOrientations().size(), 1u);
        EXPECT_FLOAT_EQ(comp->GetOrientations()[0].w, 1.0F);
        EXPECT_EQ(comp->GetTimestamps(), initial.timestamps);
        ASSERT_EQ(comp->GetWaypoints().size(), 3u);
        EXPECT_EQ(comp->GetWaypoints()[1].label, "Mid");
        EXPECT_EQ(comp->GetWaypoints()[1].mode, WaypointMode::SMOOTH);

        // Stronger sublayer shrinks waypoints from 3 to 1 with default label: must not leak weaker elements or weaker fields.
        ASSERT_TRUE(stage->AddSubLayer("layers/complex/override.usda", true));
        ASSERT_TRUE(stage->SetEditTargetLayer("layers/complex/override.usda"));
        const std::vector<Waypoint> shrunk{{"", {9.0F, 0.0F, 0.0F}, WaypointMode::LINEAR}};
        ASSERT_TRUE(WriteReflectedValueToUsd(*stage, primPath, "sky:comp:ComplexFixtureComponent:waypoints", Any(shrunk),
                                             MakeProjectReflectionOptions(false)));
        ASSERT_TRUE(CompileUsdStageToWorld(*stage, cooked, error)) << error;
        ASSERT_TRUE(InstantiateWorldAsset(cooked, world, error)) << error;
        const auto *compAfter = world->GetActors()[0]->GetComponent<ComplexFixtureComponent>();
        ASSERT_NE(compAfter, nullptr);
        ASSERT_EQ(compAfter->GetWaypoints().size(), 1u);
        EXPECT_EQ(compAfter->GetWaypoints()[0].label, "");
        EXPECT_FLOAT_EQ(compAfter->GetWaypoints()[0].offset.x, 9.0F);

        // Invalid enum token or out-of-range narrow uint8 element must fail strictly.
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:comp:ComplexFixtureComponent:modes", std::vector<std::string>{"INVALID_ENUM"}));
        EXPECT_FALSE(CompileUsdStageToWorld(*stage, cooked, error));
        ASSERT_TRUE(stage->ClearAttribute(primPath, "sky:comp:ComplexFixtureComponent:modes"));

        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:comp:ComplexFixtureComponent:channels", std::vector<uint32_t>{300u}));
        EXPECT_FALSE(CompileUsdStageToWorld(*stage, cooked, error));
    }

#if defined(SKY_USD_TEST_WEATHER)
    TEST_F(UsdSceneBuilderTest, WeatherSubsystemConfigAndComponentsRoundTripAndRejectInvalid)
    {
        const fs::path                 scenePath = root / "assets/weather_level.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        // 1. World subsystem config: WeatherConfig.
        ASSERT_TRUE(stage->EnsureScope(WORLD_CONFIG_PATH));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Weather:present", true));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Weather:enabled", true));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Weather:daySeconds", 1800.0));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Weather:timeScale", 4.0));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Weather:initial:rainRate", 0.005F));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Weather:initial:cloudCoverage", 0.75F));

        // 2. Environment actor with WeatherEnvironmentComponent (physical + celestial Lux).
        const Uuid  envId = Uuid::Create();
        std::string envPath;
        ASSERT_TRUE(stage->CreatePrim("", "Environment", "Xform", envId, envPath));
        ASSERT_TRUE(stage->SetAttribute(envPath, "sky:comp:WeatherEnvironmentComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(envPath, "sky:comp:WeatherEnvironmentComponent:environment:values:physical:steps", uint32_t{24}));
        ASSERT_TRUE(stage->SetAttribute(envPath, "sky:comp:WeatherEnvironmentComponent:environment:values:clouds:coverage", 0.6F));
        ASSERT_TRUE(stage->SetAttribute(envPath, "sky:comp:WeatherEnvironmentComponent:environment:celestial:enabled", true));
        ASSERT_TRUE(stage->SetAttribute(envPath, "sky:comp:WeatherEnvironmentComponent:environment:celestial:unit", std::string("Lux")));

        // 3. Sun actor with DirectLightComponent + WeatherCelestialLightComponent.
        const Uuid  sunId = Uuid::Create();
        std::string sunPath;
        ASSERT_TRUE(stage->CreatePrim("", "Sun", "Xform", sunId, sunPath));
        ASSERT_TRUE(stage->SetAttribute(sunPath, "sky:comp:DirectLightComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(sunPath, "sky:comp:WeatherCelestialLightComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(sunPath, "sky:comp:WeatherCelestialLightComponent:celestial:moon", false));

        // 4. Spatial weather volume actor with Sphere shape + WeatherPreset asset UUID.
        const Uuid  volId    = Uuid::Create();
        const Uuid  presetId = Uuid::Create();
        std::string volPath;
        ASSERT_TRUE(stage->CreatePrim("", "StormVolume", "Xform", volId, volPath));
        Transform volTransform;
        volTransform.translation = {25.0F, 0.0F, -10.0F};
        ASSERT_TRUE(stage->SetTransform(volPath, volTransform));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:shape", std::string("Sphere")));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:radius", 15.0F));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:blendDistance", 4.0F));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:priority", int32_t{7}));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:weight", 0.85F));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:presetAsset", presetId.ToString()));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:state:rainRate", 0.02F));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:state:cloudCoverage", 0.95F));

#if defined(SKY_USD_TEST_WEATHER_PARTICLE)
        const Uuid  rainId = Uuid::Create();
        std::string rainPath;
        ASSERT_TRUE(stage->CreatePrim("", "RainEmitter", "Xform", rainId, rainPath));
        ASSERT_TRUE(stage->SetAttribute(rainPath, "sky:comp:WeatherPrecipitationComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(rainPath, "sky:comp:WeatherPrecipitationComponent:precipitation:snow", true));
        ASSERT_TRUE(stage->SetAttribute(rainPath, "sky:comp:WeatherPrecipitationComponent:precipitation:referenceRate", 0.004F));
        ASSERT_TRUE(stage->SetAttribute(rainPath, "sky:comp:WeatherPrecipitationComponent:precipitation:exposure", 0.8F));
        ASSERT_TRUE(stage->SetAttribute(rainPath, "sky:comp:WeatherPrecipitationComponent:precipitation:windInfluence", 1.5F));
#endif

        ASSERT_TRUE(stage->Save());

        std::string    error;
        WorldAssetData cooked;
        ASSERT_TRUE(CompileUsdStageToWorld(*stage, cooked, error)) << error;
        ASSERT_TRUE(cooked.Validate(error)) << error;
        EXPECT_EQ(cooked.subSystems.size(), 1u);
        EXPECT_EQ(cooked.subSystems[0].name, "Weather");
        EXPECT_TRUE(cooked.subSystems[0].enabled);

        // WeatherVolumeComponent's presetAsset UUID must be collected into cooked asset roots as WeatherPreset.
        bool foundPresetRoot = false;
        for (const auto &ref : cooked.roots) {
            if (ref.uuid == presetId) {
                foundPresetRoot = true;
                EXPECT_EQ(ref.type, "WeatherPreset");
            }
        }
        EXPECT_TRUE(foundPresetRoot);

        WorldPtr world;
        ASSERT_TRUE(InstantiateWorldAsset(cooked, world, error)) << error;
        EXPECT_NE(world->GetSubSystem(Name("Weather")), nullptr);
        ASSERT_NE(world->GetActorByUuid(envId), nullptr);
        ASSERT_NE(world->GetActorByUuid(sunId), nullptr);
        ASSERT_NE(world->GetActorByUuid(volId), nullptr);
        EXPECT_NEAR(world->GetActorByUuid(volId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 25.0F, 1e-4F);
#if defined(SKY_USD_TEST_WEATHER_PARTICLE)
        ASSERT_NE(world->GetActorByUuid(rainId), nullptr);
#endif

        // Invalid volume enum token or invalid physical steps (1..7) must fail cook strictly.
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:shape", std::string("INVALID_SHAPE")));
        EXPECT_FALSE(CompileUsdStageToWorld(*stage, cooked, error));
        ASSERT_TRUE(stage->SetAttribute(volPath, "sky:comp:WeatherVolumeComponent:volume:shape", std::string("Sphere")));

        ASSERT_TRUE(stage->SetAttribute(envPath, "sky:comp:WeatherEnvironmentComponent:environment:values:physical:steps", uint32_t{3}));
        EXPECT_FALSE(CompileUsdStageToWorld(*stage, cooked, error));
    }
#endif

#if defined(SKY_USD_TEST_NAVIGATION)
    TEST_F(UsdSceneBuilderTest, NavigationSubsystemConfigAndComponentsRoundTripAndRejectInvalid)
    {
        const fs::path                 scenePath = root / "assets/navigation_level.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        // 1. World subsystem config: NavigationSubSystemConfig including navMeshAsset root reference.
        const Uuid navAssetId = Uuid::Create();
        ASSERT_TRUE(stage->EnsureScope(WORLD_CONFIG_PATH));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Navigation:present", true));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Navigation:enabled", true));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Navigation:navMeshAsset", navAssetId.ToString()));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Navigation:streaming", true));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Navigation:cellSize", 0.3F));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Navigation:tileSize", 10.0F));
        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Navigation:maxTiles", int32_t{512}));

        // 2. NavObstacleComponent (Box).
        const Uuid  obsId = Uuid::Create();
        std::string obsPath;
        ASSERT_TRUE(stage->CreatePrim("", "CrateObstacle", "Xform", obsId, obsPath));
        ASSERT_TRUE(stage->SetAttribute(obsPath, "sky:comp:NavObstacleComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(obsPath, "sky:comp:NavObstacleComponent:obstacle:shape", std::string("Box")));
        ASSERT_TRUE(stage->SetAttribute(obsPath, "sky:comp:NavObstacleComponent:obstacle:halfExtents", Vector3{2.0F, 1.5F, 2.0F}));

        // 3. NavModifierVolumeComponent (Water).
        const Uuid  modId = Uuid::Create();
        std::string modPath;
        ASSERT_TRUE(stage->CreatePrim("", "RiverZone", "Xform", modId, modPath));
        ASSERT_TRUE(stage->SetAttribute(modPath, "sky:comp:NavModifierVolumeComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(modPath, "sky:comp:NavModifierVolumeComponent:modifier:area", std::string("Water")));
        ASSERT_TRUE(stage->SetAttribute(modPath, "sky:comp:NavModifierVolumeComponent:modifier:halfExtents", Vector3{5.0F, 2.0F, 5.0F}));

        // 4. NavOffMeshLinkComponent (Jump).
        const Uuid  linkId = Uuid::Create();
        std::string linkPath;
        ASSERT_TRUE(stage->CreatePrim("", "JumpGap", "Xform", linkId, linkPath));
        ASSERT_TRUE(stage->SetAttribute(linkPath, "sky:comp:NavOffMeshLinkComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(linkPath, "sky:comp:NavOffMeshLinkComponent:offMeshLink:endOffset", Vector3{0.0F, 0.0F, 6.0F}));
        ASSERT_TRUE(stage->SetAttribute(linkPath, "sky:comp:NavOffMeshLinkComponent:offMeshLink:bidirectional", true));
        ASSERT_TRUE(stage->SetAttribute(linkPath, "sky:comp:NavOffMeshLinkComponent:offMeshLink:area", std::string("Jump")));

        // 5. NavAgentComponent.
        const Uuid  agentId = Uuid::Create();
        std::string agentPath;
        ASSERT_TRUE(stage->CreatePrim("", "NpcAgent", "Xform", agentId, agentPath));
        ASSERT_TRUE(stage->SetAttribute(agentPath, "sky:comp:NavAgentComponent:present", true));
        ASSERT_TRUE(stage->SetAttribute(agentPath, "sky:comp:NavAgentComponent:agent:maxSpeed", 4.5F));
        ASSERT_TRUE(stage->SetAttribute(agentPath, "sky:comp:NavAgentComponent:agent:autoMove", true));

        ASSERT_TRUE(stage->Save());

        std::string    error;
        WorldAssetData cooked;
        ASSERT_TRUE(CompileUsdStageToWorld(*stage, cooked, error)) << error;
        ASSERT_TRUE(cooked.Validate(error)) << error;
        EXPECT_EQ(cooked.subSystems.size(), 1u);
        EXPECT_EQ(cooked.subSystems[0].name, "Navigation");
        EXPECT_TRUE(cooked.subSystems[0].enabled);

        // NavigationSubSystemConfig::navMeshAsset must be collected into cooked roots as NaviMesh.
        bool foundNavRoot = false;
        for (const auto &ref : cooked.roots) {
            if (ref.uuid == navAssetId) {
                foundNavRoot = true;
                EXPECT_EQ(ref.type, "NaviMesh");
            }
        }
        EXPECT_TRUE(foundNavRoot);

        // Invalid enum token or invalid maxTiles must fail cook strictly.
        ASSERT_TRUE(stage->SetAttribute(modPath, "sky:comp:NavModifierVolumeComponent:modifier:area", std::string("INVALID_AREA")));
        EXPECT_FALSE(CompileUsdStageToWorld(*stage, cooked, error));
        ASSERT_TRUE(stage->SetAttribute(modPath, "sky:comp:NavModifierVolumeComponent:modifier:area", std::string("Water")));

        ASSERT_TRUE(stage->SetAttribute(WORLD_CONFIG_PATH, "sky:cfg:Navigation:maxTiles", int32_t{0}));
        EXPECT_FALSE(CompileUsdStageToWorld(*stage, cooked, error));
    }
#endif
} // namespace
