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
    EXPECT_EQ(DetectWorldFileKind(R"({"actors":[],"subSystems":[]})", "flat.world"), WorldFileKind::UNKNOWN);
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

TEST(LayeredSceneStageTest, PayloadArcLazyLoadUnloadAndOverrides)
{
    TempDir tmp;

    const fs::path              payloadPath = tmp.path / "payloads/block_0_0.payload.world";
    std::unique_ptr<SceneStage> payloadStage;
    ASSERT_TRUE(SceneStage::CreatePrefab(payloadPath.string(), "CellRoot", payloadStage));
    std::string towerPath;
    ASSERT_TRUE(payloadStage->CreatePrim("/CellRoot", "Tower", "Actor", Uuid::Create(), towerPath));
    ASSERT_TRUE(payloadStage->SetTranslate(towerPath, Vector3(12.0F, 0.0F, 24.0F)));
    ASSERT_TRUE(payloadStage->SetComponentPresent(towerPath, "SimpleRotateComponent", true));
    ASSERT_TRUE(payloadStage->SetComponentField(towerPath, "SimpleRotateComponent", "speed", SceneValue(2.0)));
    ASSERT_TRUE(payloadStage->Save());

    const fs::path              scenePath = tmp.path / "levels/city.world";
    std::unique_ptr<SceneStage> stage;
    ASSERT_TRUE(SceneStage::Create(scenePath.string(), stage));

    std::string cellPath;
    ASSERT_TRUE(stage->CreatePrim("", "Block_0_0", "Scope", Uuid::Create(), cellPath));
    ASSERT_TRUE(stage->AddPayload(cellPath, "../../../payloads/block_0_0.payload.world", "/CellRoot"));
    // Local layer sparse override must win over Payload opinion (LIVRPS L > R > P).
    ASSERT_TRUE(stage->SetComponentField(cellPath + "/Tower", "SimpleRotateComponent", "speed", SceneValue(9.5)));
    ASSERT_TRUE(stage->Save());

    // Open with LOAD_NONE: container prim exists with unloaded payload; payload children are NOT composed yet.
    std::unique_ptr<SceneStage> lazyStage;
    ASSERT_TRUE(SceneStage::Open(scenePath.string(), lazyStage, SceneLoadPolicy::LOAD_NONE));
    EXPECT_EQ(lazyStage->GetLoadPolicy(), SceneLoadPolicy::LOAD_NONE);
    EXPECT_FALSE(lazyStage->IsPayloadLoaded(cellPath));
    const auto payloadPrims = lazyStage->CollectPayloadPrimPaths();
    ASSERT_EQ(payloadPrims.size(), 1u);
    EXPECT_EQ(payloadPrims.front(), cellPath);

    ComposedPrim container;
    ASSERT_TRUE(lazyStage->ReadPrim(cellPath, container));
    EXPECT_TRUE(container.hasPayloads);
    EXPECT_FALSE(container.payloadLoaded);

    ComposedPrim tower;
    EXPECT_FALSE(lazyStage->ReadPrim(cellPath + "/Tower", tower));

    // Auxiliary dependency discovery still includes unloaded payloads so CookCache hashes them.
    std::vector<std::string> auxPaths;
    lazyStage->CollectAuxiliaryFilePaths(auxPaths);
    const bool hasPayloadAux = std::any_of(auxPaths.begin(), auxPaths.end(), [](const std::string &p) {
        return p.find("block_0_0.payload.world") != std::string::npos;
    });
    EXPECT_TRUE(hasPayloadAux);

    // LoadPayload emits incremental addedPrims without fullResync and preserves local sparse override.
    SceneChangeList captured;
    lazyStage->SetChangeCallback([&](const SceneChangeList &c) { captured = c; });
    ASSERT_TRUE(lazyStage->LoadPayload(cellPath));
    EXPECT_TRUE(lazyStage->IsPayloadLoaded(cellPath));
    EXPECT_FALSE(captured.fullResync);
    ASSERT_NE(std::find(captured.addedPrims.begin(), captured.addedPrims.end(), cellPath + "/Tower"), captured.addedPrims.end());

    ASSERT_TRUE(lazyStage->ReadPrim(cellPath + "/Tower", tower));
    EXPECT_TRUE(tower.fromPayload);
    EXPECT_FLOAT_EQ(tower.transform.local.translation.x, 12.0F);
    ASSERT_TRUE(tower.components.contains("SimpleRotateComponent"));
    const auto &speedVal = tower.components.at("SimpleRotateComponent").at("speed");
    ASSERT_TRUE(speedVal.IsDouble());
    EXPECT_DOUBLE_EQ(std::get<double>(speedVal.data), 9.5);

    // UnloadPayload emits incremental removedPrims without fullResync.
    captured = {};
    ASSERT_TRUE(lazyStage->UnloadPayload(cellPath));
    EXPECT_FALSE(lazyStage->IsPayloadLoaded(cellPath));
    EXPECT_FALSE(captured.fullResync);
    ASSERT_NE(std::find(captured.removedPrims.begin(), captured.removedPrims.end(), cellPath + "/Tower"), captured.removedPrims.end());
    EXPECT_FALSE(lazyStage->ReadPrim(cellPath + "/Tower", tower));

    EXPECT_TRUE(IsAuxiliarySceneLayerPath("payloads/block_0_0.payload.world"));
    EXPECT_TRUE(IsAuxiliarySceneLayerPath("city.Cell_0.payload.world"));
}

TEST(LayeredSceneStageTest, StreamingCellMetadataCompilesToWorldCellsAndLazyInstantiation)
{
    TempDir tmp;

    const fs::path              l0Payload = tmp.path / "payloads/l0.payload.world";
    const fs::path              l1Payload = tmp.path / "payloads/l1.payload.world";
    std::unique_ptr<SceneStage> pStage;
    ASSERT_TRUE(SceneStage::CreatePrefab(l0Payload.string(), "CellRoot", pStage));
    std::string bldgPath;
    ASSERT_TRUE(pStage->CreatePrim("/CellRoot", "BuildingA", "Actor", Uuid::Create(), bldgPath));
    ASSERT_TRUE(pStage->SetTranslate(bldgPath, Vector3(10.0F, 0.0F, 10.0F)));
    ASSERT_TRUE(pStage->Save());

    ASSERT_TRUE(SceneStage::CreatePrefab(l1Payload.string(), "CellRoot", pStage));
    std::string hlodMeshPath;
    ASSERT_TRUE(pStage->CreatePrim("/CellRoot", "HlodProxy", "Actor", Uuid::Create(), hlodMeshPath));
    ASSERT_TRUE(pStage->Save());

    const fs::path              scenePath = tmp.path / "levels/metro.world";
    std::unique_ptr<SceneStage> stage;
    ASSERT_TRUE(SceneStage::Create(scenePath.string(), stage));

    // Persistent sun actor + L1 HLOD cell + L0 detail cell linked by hlodCellPrimPath.
    std::string sunPath;
    ASSERT_TRUE(stage->CreatePrim("", "Sun", "Actor", Uuid::Create(), sunPath));

    const Uuid  l1Id = Uuid::Create();
    std::string l1Path;
    ASSERT_TRUE(stage->CreatePrim("", "HLOD_L1", "Scope", l1Id, l1Path));
    ASSERT_TRUE(stage->AddPayload(l1Path, "../../../payloads/l1.payload.world", "/CellRoot"));
    SceneCellMetadata l1Meta;
    l1Meta.hasBounds    = true;
    l1Meta.boundsMin    = Vector3(0.0F, 0.0F, 0.0F);
    l1Meta.boundsMax    = Vector3(512.0F, 100.0F, 512.0F);
    l1Meta.loadRadius   = 1500.0F;
    l1Meta.unloadRadius = 2000.0F;
    ASSERT_TRUE(stage->SetPrimStreamingCell(l1Path, l1Meta));

    const Uuid  l0Id = Uuid::Create();
    std::string l0Path;
    ASSERT_TRUE(stage->CreatePrim("", "Detail_L0", "Scope", l0Id, l0Path));
    ASSERT_TRUE(stage->AddPayload(l0Path, "../../../payloads/l0.payload.world", "/CellRoot"));
    SceneCellMetadata l0Meta;
    l0Meta.hasBounds        = true;
    l0Meta.boundsMin        = Vector3(0.0F, 0.0F, 0.0F);
    l0Meta.boundsMax        = Vector3(256.0F, 100.0F, 256.0F);
    l0Meta.loadRadius       = 400.0F;
    l0Meta.unloadRadius     = 550.0F;
    l0Meta.hlodCellPrimPath = l1Path;
    ASSERT_TRUE(stage->SetPrimStreamingCell(l0Path, l0Meta));
    ASSERT_TRUE(stage->Save());

    // Reopen from disk to verify streamingCell JSON round-trip and WorldAssetData::cells compilation.
    std::unique_ptr<SceneStage> reopened;
    ASSERT_TRUE(SceneStage::Open(scenePath.string(), reopened));

    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(CompileSceneStageToWorld(*reopened, cooked, error)) << error;
    EXPECT_EQ(cooked.actors.size(), 1u);
    ASSERT_EQ(cooked.cells.size(), 2u);

    const WorldCellAsset *cookedL0 = nullptr;
    const WorldCellAsset *cookedL1 = nullptr;
    for (const auto &c : cooked.cells) {
        if (c.id == l0Id) {
            cookedL0 = &c;
        } else if (c.id == l1Id) {
            cookedL1 = &c;
        }
    }
    ASSERT_NE(cookedL0, nullptr);
    ASSERT_NE(cookedL1, nullptr);
    EXPECT_EQ(cookedL0->desc.hlodCell, l1Id);
    EXPECT_FLOAT_EQ(cookedL0->desc.loadRadius, 400.0F);
    EXPECT_FLOAT_EQ(cookedL0->desc.unloadRadius, 550.0F);
    EXPECT_EQ(cookedL0->actors.size(), 2u); // Detail_L0 root + BuildingA child
    EXPECT_EQ(cookedL1->actors.size(), 2u); // HLOD_L1 root + HlodProxy child

    // InstantiateWorldAsset uses lazy cells: unloaded cells allocate zero Actor instances upfront.
    WorldPtr world;
    ASSERT_TRUE(InstantiateWorldAsset(cooked, world, error)) << error;
    auto &streaming = world->GetStreaming();
    EXPECT_EQ(streaming.GetCellCount(), 2u);
    EXPECT_FALSE(streaming.IsCellMaterialized(l0Id));
    EXPECT_FALSE(streaming.IsCellMaterialized(l1Id));

    WorldStreamingPolicy policy;
    policy.loadRadius   = 400.0F;
    policy.readyRadius  = 480.0F;
    policy.unloadRadius = 550.0F;

    for (int i = 0; i < 6; ++i) {
        streaming.UpdateSpatial(Vector3(100.0F, 0.0F, 100.0F), policy);
        streaming.Tick();
    }
    EXPECT_EQ(streaming.GetState(l0Id), WorldCellState::Active);
    EXPECT_TRUE(streaming.IsCellMaterialized(l0Id));
    EXPECT_EQ(streaming.GetState(l1Id), WorldCellState::Unloaded);
    EXPECT_FALSE(streaming.IsCellMaterialized(l1Id));

    // Move out of L0 range into L1 HLOD range: L0 retires and frees definitions, L1 materializes & activates.
    for (int i = 0; i < 6; ++i) {
        streaming.UpdateSpatial(Vector3(1200.0F, 0.0F, 100.0F), policy);
        streaming.Tick();
    }
    EXPECT_EQ(streaming.GetState(l0Id), WorldCellState::Unloaded);
    EXPECT_FALSE(streaming.IsCellMaterialized(l0Id));
    EXPECT_EQ(streaming.GetState(l1Id), WorldCellState::Active);
    EXPECT_TRUE(streaming.IsCellMaterialized(l1Id));
}
