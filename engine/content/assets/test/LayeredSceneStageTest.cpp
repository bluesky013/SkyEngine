#include <content/assets/WorldAsset.h>
#include <content/scene/SceneInterchange.h>
#include <content/scene/SceneLayer.h>
#include <content/scene/SceneReflection.h>
#include <content/scene/SceneStage.h>
#include <content/scene/SceneWorldCompiler.h>

#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <gtest/gtest.h>

#include <filesystem>

using namespace sky;
using namespace sky::scene;
namespace fs = std::filesystem;

namespace {
    struct TempDir {
        fs::path path;
        TempDir()
        {
            path = fs::temp_directory_path() / ("sky_scene_test_" + Uuid::Create().ToString());
            fs::create_directories(path);
        }
        ~TempDir()
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    };
} // namespace

TEST(LayeredSceneStageTest, SublayerOverridesReorderMuteAndClearOpinion)
{
    TempDir                        tmp;
    const fs::path                 scenePath = tmp.path / "town.world";
    std::unique_ptr<SceneStage>    stage;
    ASSERT_TRUE(SceneStage::Create(scenePath.string(), stage));
    EXPECT_FALSE(stage->IsDirty());

    // Default edit layer is base.layer.world, not assembly root.
    EXPECT_NE(stage->GetEditTargetLayerPath(), stage->GetRootLayerPath());
    EXPECT_TRUE(stage->GetEditTargetLayerPath().ends_with("base.layer.world"));

    std::string lampPath;
    const Uuid  lampId = Uuid::Create();
    ASSERT_TRUE(stage->CreatePrim("", "Lamp", "Actor", lampId, lampPath));
    EXPECT_EQ(lampPath, "/World/Lamp");
    ASSERT_TRUE(stage->SetTranslate(lampPath, Vector3(1.0F, 2.0F, 3.0F)));
    ASSERT_TRUE(stage->SetScale(lampPath, Vector3(2.0F, 2.0F, 2.0F)));
    ASSERT_TRUE(stage->SetComponentPresent(lampPath, "SimpleRotateComponent", true));
    ASSERT_TRUE(stage->SetComponentField(lampPath, "SimpleRotateComponent", "Speed", SceneValue(3.0)));
    ASSERT_TRUE(stage->Save());

    // Add stronger collaborator sublayer and write sparse translation + Speed override.
    ASSERT_TRUE(stage->AddSubLayer("layers/town/agent.layer.world", true));
    ASSERT_TRUE(stage->SetEditTargetLayer("layers/town/agent.layer.world"));

    SceneChangeList lastChanges;
    stage->SetChangeCallback([&](const SceneChangeList &c) { lastChanges = c; });

    Transform beforeTr;
    beforeTr.translation = Vector3(1.0F, 2.0F, 3.0F);
    beforeTr.scale       = Vector3(2.0F, 2.0F, 2.0F);
    Transform afterTr    = beforeTr;
    afterTr.translation  = Vector3(10.0F, 2.0F, 3.0F);
    ASSERT_TRUE(stage->SetTransformSparse(lampPath, beforeTr, afterTr));
    EXPECT_FALSE(lastChanges.fullResync);
    ASSERT_EQ(lastChanges.transformChangedPrims.size(), 1u);
    EXPECT_EQ(lastChanges.transformChangedPrims[0], lampPath);

    // Only translate is authored in agent layer; scale stays inherited from base.
    ComposedTransform tr;
    ASSERT_TRUE(stage->ReadTransform(lampPath, tr));
    EXPECT_FLOAT_EQ(tr.local.translation.x, 10.0F);
    EXPECT_FLOAT_EQ(tr.local.scale.x, 2.0F);
    EXPECT_TRUE(tr.translateAuthoredInEdit);
    EXPECT_FALSE(tr.orientAuthoredInEdit);
    EXPECT_FALSE(tr.scaleAuthoredInEdit);

    ASSERT_TRUE(stage->SetComponentField(lampPath, "SimpleRotateComponent", "Speed", SceneValue(9.5)));
    EXPECT_FALSE(lastChanges.fullResync);
    ASSERT_EQ(lastChanges.componentChanges.size(), 1u);
    EXPECT_EQ(lastChanges.componentChanges[0].componentName, "SimpleRotateComponent");

    // Muting agent layer is a transient SessionLayer operation: reveals base values without dirtying disk layers.
    ASSERT_TRUE(stage->Save());
    EXPECT_FALSE(stage->IsDirty());
    ASSERT_TRUE(stage->SetLayerMuted("layers/town/agent.layer.world", true));
    EXPECT_TRUE(stage->IsLayerMuted("layers/town/agent.layer.world"));
    EXPECT_FALSE(stage->IsDirty());
    EXPECT_TRUE(stage->HasSessionOverrides());
    ASSERT_TRUE(stage->ReadTransform(lampPath, tr));
    EXPECT_FLOAT_EQ(tr.local.translation.x, 1.0F);

    // Unmuting restores agent override without dirtying root layer.
    ASSERT_TRUE(stage->SetLayerMuted("layers/town/agent.layer.world", false));
    EXPECT_FALSE(stage->IsDirty());
    EXPECT_FALSE(stage->HasSessionOverrides());
    ASSERT_TRUE(stage->ReadTransform(lampPath, tr));
    EXPECT_FLOAT_EQ(tr.local.translation.x, 10.0F);

    // Transient SessionLayer transform overrides strongest layer without dirtying disk files.
    Transform previewTr;
    previewTr.translation = Vector3(42.0F, 0.0F, 0.0F);
    ASSERT_TRUE(stage->SetSessionTransform(lampPath, previewTr));
    EXPECT_FALSE(stage->IsDirty());
    ASSERT_TRUE(stage->ReadTransform(lampPath, tr));
    EXPECT_FLOAT_EQ(tr.local.translation.x, 42.0F);
    ASSERT_TRUE(stage->ClearSessionTransform(lampPath));
    ASSERT_TRUE(stage->ReadTransform(lampPath, tr));
    EXPECT_FLOAT_EQ(tr.local.translation.x, 10.0F);
    ASSERT_TRUE(stage->SetSessionTransform(lampPath, previewTr));
    stage->ClearSessionLayer();
    EXPECT_FALSE(stage->HasSessionOverrides());
    ASSERT_TRUE(stage->ReadTransform(lampPath, tr));
    EXPECT_FLOAT_EQ(tr.local.translation.x, 10.0F);

    // Reordering base ahead of agent makes base win.
    ASSERT_TRUE(stage->ReorderSubLayer("layers/town/base.layer.world", 0));
    ASSERT_TRUE(stage->ReadTransform(lampPath, tr));
    EXPECT_FLOAT_EQ(tr.local.translation.x, 1.0F);

    // Restore agent to front, clear opinion, verify base returns & empty over is pruned.
    ASSERT_TRUE(stage->ReorderSubLayer("layers/town/agent.layer.world", 0));
    ASSERT_TRUE(stage->SetEditTargetLayer("layers/town/agent.layer.world"));
    ASSERT_TRUE(stage->ClearTransformChannel(lampPath, TransformChannel::TRANSLATE));
    ASSERT_TRUE(stage->ClearComponentField(lampPath, "SimpleRotateComponent", "Speed"));
    ASSERT_TRUE(stage->ReadTransform(lampPath, tr));
    EXPECT_FLOAT_EQ(tr.local.translation.x, 1.0F);
    const auto *agentData = stage->GetLayerData(stage->GetEditTargetLayerPath());
    ASSERT_NE(agentData, nullptr);
    EXPECT_TRUE(agentData->prims.empty());
}

TEST(LayeredSceneStageTest, PrefabMultiInstanceOverridesNestedAndCycleDetection)
{
    TempDir tmp;

    // Create leaf Prefab: bulb.prefab.world (/Bulb)
    const fs::path              bulbPath = tmp.path / "prefabs/bulb.prefab.world";
    std::unique_ptr<SceneStage> bulbStage;
    ASSERT_TRUE(SceneStage::CreatePrefab(bulbPath.string(), "Bulb", bulbStage));
    ASSERT_TRUE(bulbStage->SetComponentPresent("/Bulb", "SimpleRotateComponent", true));
    ASSERT_TRUE(bulbStage->SetComponentField("/Bulb", "SimpleRotateComponent", "Speed", SceneValue(4.0)));
    ASSERT_TRUE(bulbStage->Save());

    // Create parent Prefab: lamp.prefab.world (/Lamp referencing /Lamp/Glow -> bulb.prefab.world)
    const fs::path              lampPrefabPath = tmp.path / "prefabs/lamp.prefab.world";
    std::unique_ptr<SceneStage> lampPrefab;
    ASSERT_TRUE(SceneStage::CreatePrefab(lampPrefabPath.string(), "Lamp", lampPrefab));
    std::string glowPath;
    ASSERT_TRUE(lampPrefab->InstantiatePrefab("/Lamp", "Glow", "bulb.prefab.world", "/Bulb", Uuid::Create(), glowPath));
    ASSERT_TRUE(lampPrefab->SetTranslate(glowPath, Vector3(0.0F, 3.0F, 0.0F)));
    ASSERT_TRUE(lampPrefab->Save());

    // Create scene referencing lamp.prefab.world twice.
    const fs::path              scenePath = tmp.path / "levels/street.world";
    std::unique_ptr<SceneStage> stage;
    ASSERT_TRUE(SceneStage::Create(scenePath.string(), stage));

    std::string lampA;
    std::string lampB;
    ASSERT_TRUE(stage->InstantiatePrefab("", "LampA", "../../../prefabs/lamp.prefab.world", "/Lamp", Uuid::Create(), lampA));
    ASSERT_TRUE(stage->InstantiatePrefab("", "LampB", "../../../prefabs/lamp.prefab.world", "/Lamp", Uuid::Create(), lampB));
    ASSERT_TRUE(stage->SetTranslate(lampA, Vector3(-5.0F, 0.0F, 0.0F)));
    ASSERT_TRUE(stage->SetTranslate(lampB, Vector3(5.0F, 0.0F, 0.0F)));

    // Override nested Prefab child only on LampA; LampB keeps prefab default.
    const std::string glowA = lampA + "/Glow";
    const std::string glowB = lampB + "/Glow";
    ASSERT_TRUE(stage->SetComponentField(glowA, "SimpleRotateComponent", "Speed", SceneValue(12.0)));

    ComposedPrim primGlowA;
    ComposedPrim primGlowB;
    ASSERT_TRUE(stage->ReadPrim(glowA, primGlowA));
    ASSERT_TRUE(stage->ReadPrim(glowB, primGlowB));
    EXPECT_TRUE(primGlowA.fromReference);
    EXPECT_TRUE(primGlowB.fromReference);
    EXPECT_NE(primGlowA.uuid, primGlowB.uuid);
    EXPECT_EQ(primGlowA.uuid, DeriveDeterministicPrimUuid(glowA));
    EXPECT_EQ(primGlowB.uuid, DeriveDeterministicPrimUuid(glowB));

    ScenePropertyOrigin originA;
    ScenePropertyOrigin originB;
    ASSERT_TRUE(stage->ReadComponentField(glowA, "SimpleRotateComponent", "Speed", originA));
    ASSERT_TRUE(stage->ReadComponentField(glowB, "SimpleRotateComponent", "Speed", originB));
    EXPECT_TRUE(originA.authoredInEditLayer);
    EXPECT_FALSE(originB.authoredInEditLayer);
    EXPECT_TRUE(originB.fromReference);

    // CollectAuxiliaryFilePaths includes base sublayer + both transitive prefabs.
    std::vector<std::string> aux;
    stage->CollectAuxiliaryFilePaths(aux);
    EXPECT_GE(aux.size(), 3u);

    // Compile to binary WorldAssetData and instantiate runtime World.
    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(CompileSceneStageToWorld(*stage, cooked, error)) << error;
    WorldPtr world;
    ASSERT_TRUE(InstantiateWorldAsset(cooked, world, error)) << error;
    auto *actorGlowA = world->GetActorByUuid(primGlowA.uuid);
    auto *actorGlowB = world->GetActorByUuid(primGlowB.uuid);
    ASSERT_NE(actorGlowA, nullptr);
    ASSERT_NE(actorGlowB, nullptr);
    EXPECT_FLOAT_EQ(actorGlowA->GetComponent<SimpleRotateComponent>()->GetSpeed(), 12.0F);
    EXPECT_FLOAT_EQ(actorGlowB->GetComponent<SimpleRotateComponent>()->GetSpeed(), 4.0F);

    // ClearOpinion on LampA/Glow reverts cleanly to Prefab value (4.0).
    ASSERT_TRUE(stage->ClearComponentField(glowA, "SimpleRotateComponent", "Speed"));
    ASSERT_TRUE(CompileSceneStageToWorld(*stage, cooked, error)) << error;
    ASSERT_TRUE(InstantiateWorldAsset(cooked, world, error)) << error;
    EXPECT_FLOAT_EQ(world->GetActorByUuid(primGlowA.uuid)->GetComponent<SimpleRotateComponent>()->GetSpeed(), 4.0F);

    // Deactivating a Prefab child hides only that instance's child without modifying the Prefab.
    ASSERT_TRUE(stage->RemovePrim(glowA));
    EXPECT_FALSE(stage->ReadPrim(glowA, primGlowA));
    EXPECT_TRUE(stage->ReadPrim(glowB, primGlowB));

    // Cycle detection fails closed.
    const fs::path              cycA = tmp.path / "prefabs/cyc_a.prefab.world";
    const fs::path              cycB = tmp.path / "prefabs/cyc_b.prefab.world";
    std::unique_ptr<SceneStage> sA;
    std::unique_ptr<SceneStage> sB;
    ASSERT_TRUE(SceneStage::CreatePrefab(cycA.string(), "A", sA));
    ASSERT_TRUE(SceneStage::CreatePrefab(cycB.string(), "B", sB));
    ASSERT_TRUE(sA->AddReference("/A", "cyc_b.prefab.world", "/B"));
    ASSERT_TRUE(sA->Save());
    const auto cycleStatus = sB->AddReference("/B", "cyc_a.prefab.world", "/A");
    EXPECT_FALSE(cycleStatus);
    EXPECT_EQ(cycleStatus.code, SceneError::COMPOSITION_FAILED);
}

TEST(LayeredSceneStageTest, SaveSubtreeAsPrefabAndDetectWorldKinds)
{
    TempDir                     tmp;
    const fs::path              scenePath = tmp.path / "main.world";
    std::unique_ptr<SceneStage> stage;
    ASSERT_TRUE(SceneStage::Create(scenePath.string(), stage));

    std::string rootPath;
    std::string childPath;
    ASSERT_TRUE(stage->CreatePrim("", "Bench", "Actor", Uuid::Create(), rootPath));
    ASSERT_TRUE(stage->SetTranslate(rootPath, Vector3(4.0F, 0.0F, 2.0F)));
    ASSERT_TRUE(stage->CreatePrim(rootPath, "Seat", "Actor", Uuid::Create(), childPath));
    ASSERT_TRUE(stage->SetTranslate(childPath, Vector3(0.0F, 0.5F, 0.0F)));

    const fs::path prefabOut = tmp.path / "prefabs/bench.prefab.world";
    ASSERT_TRUE(stage->SaveSubtreeAsPrefab(rootPath, prefabOut.string(), true));
    ASSERT_TRUE(stage->Save());

    ComposedPrim seat;
    ASSERT_TRUE(stage->ReadPrim(childPath, seat));
    EXPECT_TRUE(seat.fromReference);
    EXPECT_FLOAT_EQ(seat.transform.local.translation.y, 0.5F);

    EXPECT_EQ(DetectWorldFileKind(R"({"skySceneVersion":1,"role":"assembly"})", "main.world"), WorldFileKind::LAYERED_ASSEMBLY);
    EXPECT_EQ(DetectWorldFileKind(R"({"skySceneVersion":1,"role":"sublayer"})", "layers/main/base.layer.world"), WorldFileKind::LAYERED_SUBLAYER);
    EXPECT_EQ(DetectWorldFileKind(R"({"skySceneVersion":1,"role":"prefab"})", "prefabs/bench.prefab.world"), WorldFileKind::LAYERED_PREFAB);
    EXPECT_EQ(DetectWorldFileKind(R"({"actors":[],"subSystems":[]})", "legacy.world"), WorldFileKind::LEGACY_FLAT);
    EXPECT_TRUE(IsAuxiliarySceneLayerPath("layers/main/base.layer.world"));
    EXPECT_TRUE(IsAuxiliarySceneLayerPath("prefabs/bench.prefab.world"));
    EXPECT_FALSE(IsAuxiliarySceneLayerPath("levels/main.world"));
}

TEST(LayeredSceneStageTest, ReferenceListOpNonDestructiveDeleteAcrossSublayers)
{
    TempDir tmp;

    const fs::path              prefabPath = tmp.path / "prefabs/prop.prefab.world";
    std::unique_ptr<SceneStage> prefabStage;
    ASSERT_TRUE(SceneStage::CreatePrefab(prefabPath.string(), "Prop", prefabStage));
    std::string childPath;
    ASSERT_TRUE(prefabStage->CreatePrim("/Prop", "Badge", "Actor", Uuid::Create(), childPath));
    ASSERT_TRUE(prefabStage->Save());

    const fs::path              scenePath = tmp.path / "levels/arena.world";
    std::unique_ptr<SceneStage> stage;
    ASSERT_TRUE(SceneStage::Create(scenePath.string(), stage));
    std::string instPath;
    ASSERT_TRUE(stage->InstantiatePrefab("", "PropInst", "../../../prefabs/prop.prefab.world", "/Prop", Uuid::Create(), instPath));
    ASSERT_TRUE(stage->Save());

    ComposedPrim badge;
    ASSERT_TRUE(stage->ReadPrim(instPath + "/Badge", badge));

    // Stronger sublayer removes the weaker layer's reference via non-destructive ListOp delete.
    ASSERT_TRUE(stage->AddSubLayer("layers/arena/override.layer.world", true));
    ASSERT_TRUE(stage->SetEditTargetLayer("layers/arena/override.layer.world"));
    ASSERT_TRUE(stage->RemoveReference(instPath, "../../../prefabs/prop.prefab.world", "/Prop"));
    EXPECT_FALSE(stage->ReadPrim(instPath + "/Badge", badge));
    ASSERT_TRUE(stage->Save());

    // Reopening from disk preserves the delete ListOp cleanly.
    std::unique_ptr<SceneStage> reopened;
    ASSERT_TRUE(SceneStage::Open(scenePath.string(), reopened));
    EXPECT_FALSE(reopened->ReadPrim(instPath + "/Badge", badge));
}
