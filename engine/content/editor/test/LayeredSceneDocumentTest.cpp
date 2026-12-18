#include <content/editor/LayeredSceneDocument.h>
#include <content/scene/SceneStage.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <editor/core/property/PropertyModel.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

using namespace sky;
using namespace sky::editor;
using namespace sky::scene;
namespace fs = std::filesystem;

namespace {
    struct TempDir {
        fs::path path;
        TempDir()
        {
            path = fs::temp_directory_path() / ("sky_layered_doc_test_" + Uuid::Create().ToString());
            fs::create_directories(path);
        }
        ~TempDir()
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    };
} // namespace

TEST(LayeredSceneDocumentTest, IncrementalSyncSparseTransformUndoAndPrefabOverrides)
{
    TempDir        tmp;
    const fs::path scenePath = tmp.path / "assets/levels/town.world";
    {
        std::unique_ptr<SceneStage> stage;
        ASSERT_TRUE(SceneStage::Create(scenePath.string(), stage));
    }

    SceneDocumentOpenContext ctx{Uuid::Create(), tmp.path.string(), scenePath.string(), {}, {}};
    LayeredSceneDocument     doc(ctx);
    ASSERT_TRUE(doc.Load()) << doc.GetLastError();
    EXPECT_FALSE(doc.IsReadOnly());

    const uint64_t initialGen = doc.GetProjectionGeneration();

    // 1. Create Actor incrementally (no full World rebuild).
    const Uuid            actorId = Uuid::Create();
    SceneStructureRequest createReq;
    createReq.operation     = SceneStructureOperation::CREATE;
    createReq.createdEntity = actorId;
    createReq.name          = "Spinner";
    createReq.creatorId     = "Actor";
    auto createCmd          = doc.MakeStructureCommand(createReq);
    ASSERT_NE(createCmd, nullptr);
    ASSERT_TRUE(createCmd->TryDo()) << doc.GetLastError();
    EXPECT_EQ(doc.GetProjectionGeneration(), initialGen);

    ASSERT_NE(doc.GetWorld()->GetActorByUuid(actorId), nullptr);

    // 2. Add SimpleRotateComponent incrementally.
    SceneComponentRequest addComp;
    addComp.operation     = SceneComponentOperation::ADD;
    addComp.entity        = actorId;
    addComp.componentType = TypeInfo<SimpleRotateComponent>::RegisteredId();
    addComp.revision      = doc.GetEditRevision();
    auto addCompCmd       = doc.MakeComponentCommand(addComp);
    ASSERT_NE(addCompCmd, nullptr);
    ASSERT_TRUE(addCompCmd->TryDo()) << doc.GetLastError();
    EXPECT_EQ(doc.GetProjectionGeneration(), initialGen);

    // Set base scale + speed, save base layer.
    SceneTransformState trState;
    ASSERT_TRUE(doc.ReadTransform(actorId, trState));
    Transform baseTr = trState.local;
    baseTr.scale     = Vector3(2.0F, 2.0F, 2.0F);
    auto baseTrCmd   = doc.MakeTransformCommand(trState, baseTr);
    ASSERT_TRUE(baseTrCmd->TryDo()) << doc.GetLastError();
    EXPECT_EQ(doc.GetProjectionGeneration(), initialGen);

    // Edit Speed via Inspector IEditorPropertySource -> must NOT trigger full World rebuild.
    PropertyDescriptor speedProp;
    for (const auto &obj : doc.Resolve(actorId)) {
        for (const auto &prop : PropertyModel::BuildDescriptors(obj)) {
            if (prop.GetCategory() == "SimpleRotateComponent" && prop.GetName() == "Speed") {
                speedProp = prop;
            }
        }
    }
    ASSERT_TRUE(speedProp.IsValid());
    auto editBaseSpeed = doc.MakeEditCommand(actorId, speedProp, Any(3.5F));
    ASSERT_NE(editBaseSpeed, nullptr);
    ASSERT_TRUE(editBaseSpeed->TryDo()) << doc.GetLastError();
    EXPECT_EQ(doc.GetProjectionGeneration(), initialGen);
    EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>()->GetSpeed(), 3.5F);
    ASSERT_TRUE(doc.Save());

    // 3. Add stronger collaborator sublayer, drag translate ONLY -> scale must stay sparse (not authored in strong layer).
    ASSERT_TRUE(doc.AddSubLayer("layers/town/agent.layer.world"));
    ASSERT_TRUE(doc.SetActiveEditLayer("layers/town/agent.layer.world"));
    ASSERT_TRUE(doc.ReadTransform(actorId, trState));
    Transform movedTr   = trState.local;
    movedTr.translation = Vector3(8.0F, 0.0F, 0.0F);
    auto moveCmd        = doc.MakeTransformCommand(trState, movedTr);
    ASSERT_TRUE(moveCmd->TryDo()) << doc.GetLastError();
    EXPECT_EQ(doc.GetProjectionGeneration(), initialGen);

    ScenePropertyOrigin scaleOrigin;
    ASSERT_TRUE(doc.GetStage()->ReadTransformChannel("/World/Spinner", TransformChannel::SCALE, scaleOrigin));
    EXPECT_FALSE(scaleOrigin.authoredInEditLayer);

    // Override Speed in agent layer, verify ClearOpinion reverts to base 3.5 without rebuilding World.
    auto overrideSpeed = doc.MakeEditCommand(actorId, speedProp, Any(11.0F));
    ASSERT_TRUE(overrideSpeed->TryDo()) << doc.GetLastError();
    EXPECT_EQ(doc.GetProjectionGeneration(), initialGen);
    EXPECT_TRUE(doc.CanClearOpinion(actorId, speedProp));
    EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>()->GetSpeed(), 11.0F);

    auto clearSpeed = doc.MakeClearOpinionCommand(actorId, speedProp);
    ASSERT_TRUE(clearSpeed->TryDo()) << doc.GetLastError();
    EXPECT_EQ(doc.GetProjectionGeneration(), initialGen);
    EXPECT_FALSE(doc.CanClearOpinion(actorId, speedProp));
    EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>()->GetSpeed(), 3.5F);

    // Undo after switching edit layer reverts ONLY agent layer.
    ASSERT_TRUE(doc.SetActiveEditLayer("layers/town/base.layer.world"));
    ASSERT_TRUE(clearSpeed->TryUndo()) << doc.GetLastError();
    EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>()->GetSpeed(), 11.0F);

    // 4. Unversioned non-layered .world file is rejected (no legacy flat .world authoring fallback).
    const fs::path flatPath = tmp.path / "assets/levels/flat.world";
    {
        std::ofstream os(flatPath);
        os << R"({"actors":[],"subSystems":[]})";
    }
    SceneDocumentOpenContext flatCtx{Uuid::Create(), tmp.path.string(), flatPath.string(), {}, {}};
    LayeredSceneDocument     flatDoc(flatCtx);
    EXPECT_FALSE(flatDoc.Load());
    EXPECT_FALSE(flatDoc.GetLastError().empty());
}

TEST(LayeredSceneDocumentTest, PayloadLoadAndUnloadSyncsIncrementallyWithoutWorldRebuild)
{
    TempDir tmp;

    const fs::path              payloadPath = tmp.path / "assets/payloads/district.payload.world";
    std::unique_ptr<SceneStage> payloadStage;
    ASSERT_TRUE(SceneStage::CreatePrefab(payloadPath.string(), "DistrictRoot", payloadStage));
    std::string propPath;
    ASSERT_TRUE(payloadStage->CreatePrim("/DistrictRoot", "Kiosk", "Actor", Uuid::Create(), propPath));
    ASSERT_TRUE(payloadStage->SetTranslate(propPath, Vector3(5.0F, 0.0F, 7.0F)));
    ASSERT_TRUE(payloadStage->Save());

    const fs::path              scenePath = tmp.path / "assets/levels/metro.world";
    std::unique_ptr<SceneStage> stage;
    ASSERT_TRUE(SceneStage::Create(scenePath.string(), stage));
    std::string districtPath;
    ASSERT_TRUE(stage->CreatePrim("", "DistrictA", "Scope", Uuid::Create(), districtPath));
    ASSERT_TRUE(stage->AddPayload(districtPath, "../../../payloads/district.payload.world", "/DistrictRoot"));
    ASSERT_TRUE(stage->Save());

    SceneDocumentOpenContext ctx{Uuid::Create(), tmp.path.string(), scenePath.string(), {}, {}};
    LayeredSceneDocument     doc(ctx);
    ASSERT_TRUE(doc.LoadWithPolicy(SceneLoadPolicy::LOAD_NONE)) << doc.GetLastError();
    EXPECT_FALSE(doc.IsDirty());
    EXPECT_FALSE(doc.IsPayloadLoaded(districtPath));
    EXPECT_EQ(doc.GetWorld()->GetActors().size(), 1u); // Only DistrictA container prim

    const uint64_t genBefore = doc.GetProjectionGeneration();

    ASSERT_TRUE(doc.LoadPayload(districtPath)) << doc.GetLastError();
    EXPECT_EQ(doc.GetProjectionGeneration(), genBefore);
    EXPECT_FALSE(doc.IsDirty());
    EXPECT_TRUE(doc.IsPayloadLoaded(districtPath));
    EXPECT_EQ(doc.GetWorld()->GetActors().size(), 2u); // DistrictA + Kiosk

    ASSERT_TRUE(doc.UnloadPayload(districtPath)) << doc.GetLastError();
    EXPECT_EQ(doc.GetProjectionGeneration(), genBefore);
    EXPECT_FALSE(doc.IsDirty());
    EXPECT_FALSE(doc.IsPayloadLoaded(districtPath));
    EXPECT_EQ(doc.GetWorld()->GetActors().size(), 1u);
}
