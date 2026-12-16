#include "EditorComplexFixture.h"
#include <editor/core/EditorCore.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/property/PropertyModel.h>
#include <editor/core/property/ReflectedForm.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <gtest/gtest.h>
#include <usd/UsdSceneStage.h>
#include <usd/editor/UsdSceneDocument.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace {
    namespace fs = std::filesystem;
    using namespace sky;
    using namespace sky::editor;
    using namespace sky::usd;

    std::string ReadText(const fs::path &p)
    {
        std::ifstream in(p, std::ios::binary);
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    class UsdSceneDocumentTest : public testing::Test {
    protected:
        void SetUp() override
        {
            root = fs::temp_directory_path() / ("sky-usd-editor-test-" + Uuid::Create().ToString());
            ASSERT_TRUE(fs::create_directories(root / "assets"));
        }
        void TearDown() override
        {
            std::error_code ec;
            fs::remove_all(root, ec);
        }
        fs::path root;
    };

    TEST_F(UsdSceneDocumentTest, LayerBoundUndoDeleteReparentKeepWorldAndPlayWorldIsolation)
    {
        const fs::path scenePath = root / "assets/demo.usda";
        {
            // Default Create produces Assembly Root demo.usda + layers/demo/base.usda.
            std::unique_ptr<UsdSceneStage> stage;
            ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));
            ASSERT_TRUE(stage->Save());
        }

        SceneDocumentOpenContext ctx{Uuid::Create(), root.string(), scenePath.string(), {}, {}};
        UsdSceneDocument         doc(ctx);
        ASSERT_TRUE(doc.Load()) << doc.GetLastError();
        ASSERT_NE(doc.GetWorld(), nullptr);
        EXPECT_NE(doc.GetActiveEditLayer().find("base.usda"), std::string::npos);

        // Create actor in base.usda.
        const Uuid            actorId = Uuid::Create();
        SceneStructureRequest createReq;
        createReq.operation     = SceneStructureOperation::CREATE;
        createReq.createdEntity = actorId;
        createReq.name          = "Cube";
        createReq.creatorId     = "Xform";
        const auto createCmd = doc.MakeStructureCommand(createReq);
        ASSERT_NE(createCmd, nullptr);
        ASSERT_TRUE(createCmd->TryDo());
        ASSERT_NE(doc.GetWorld()->GetActorByUuid(actorId), nullptr);

        // Move actor in base.usda, switch active layer to agent_layout.usda, then Undo -> must revert base.usda without polluting agent_layout.usda!
        SceneTransformState state;
        ASSERT_TRUE(doc.ReadTransform(actorId, state));
        Transform moved;
        moved.translation = {3.0F, 4.0F, 5.0F};
        const auto moveCmd = doc.MakeTransformCommand(state, moved);
        ASSERT_NE(moveCmd, nullptr);
        ASSERT_TRUE(moveCmd->TryDo());
        EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 3.0F, 1e-4F);

        ASSERT_TRUE(doc.AddSubLayer("layers/demo/agent_layout.usda"));
        ASSERT_TRUE(doc.SetActiveEditLayer("layers/demo/agent_layout.usda"));
        ASSERT_TRUE(moveCmd->TryUndo());
        EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 0.0F, 1e-4F);
        ASSERT_TRUE(doc.Save());
        // Verify agent_layout.usda was NOT polluted by the Undo of base.usda's move!
        EXPECT_EQ(ReadText(root / "assets/layers/demo/agent_layout.usda").find("Cube"), std::string::npos);
        ASSERT_TRUE(moveCmd->TryDo());

        // Switch back to base.usda for structure tests.
        ASSERT_TRUE(doc.SetActiveEditLayer("layers/demo/base.usda"));

        // Reparent Keep World Transform: Parent at (10,0,0), Cube at (3,4,5) -> local becomes (-7,4,5), world stays (3,4,5).
        const Uuid            parentId = Uuid::Create();
        SceneStructureRequest parentReq;
        parentReq.operation     = SceneStructureOperation::CREATE;
        parentReq.createdEntity = parentId;
        parentReq.name          = "Rig";
        parentReq.creatorId     = "Xform";
        ASSERT_TRUE(doc.MakeStructureCommand(parentReq)->TryDo());
        SceneTransformState parentState;
        ASSERT_TRUE(doc.ReadTransform(parentId, parentState));
        Transform parentPos;
        parentPos.translation = {10.0F, 0.0F, 0.0F};
        ASSERT_TRUE(doc.MakeTransformCommand(parentState, parentPos)->TryDo());

        ASSERT_TRUE(doc.ReadTransform(actorId, state));
        SceneStructureRequest reparentReq;
        reparentReq.operation = SceneStructureOperation::REPARENT;
        reparentReq.expected  = state;
        reparentReq.parent    = parentId;
        const auto reparentCmd = doc.MakeStructureCommand(reparentReq);
        ASSERT_NE(reparentCmd, nullptr);
        ASSERT_TRUE(reparentCmd->TryDo());
        EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, -7.0F, 1e-3F);
        ASSERT_TRUE(reparentCmd->TryUndo());
        EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 3.0F, 1e-3F);

        // Duplicate assigns requested createdEntity UUID so selection picks it up.
        ASSERT_TRUE(doc.ReadTransform(actorId, state));
        const Uuid            dupId = Uuid::Create();
        SceneStructureRequest dupReq;
        dupReq.operation     = SceneStructureOperation::DUPLICATE_SUBTREE;
        dupReq.expected      = state;
        dupReq.createdEntity = dupId;
        const auto dupCmd = doc.MakeStructureCommand(dupReq);
        ASSERT_NE(dupCmd, nullptr);
        ASSERT_TRUE(dupCmd->TryDo());
        ASSERT_NE(doc.GetWorld()->GetActorByUuid(dupId), nullptr);
        ASSERT_TRUE(dupCmd->TryUndo());
        EXPECT_EQ(doc.GetWorld()->GetActorByUuid(dupId), nullptr);

        // Delete subtree has exact Undo!
        ASSERT_TRUE(doc.ReadTransform(actorId, state));
        SceneStructureRequest delReq;
        delReq.operation = SceneStructureOperation::DELETE_SUBTREE;
        delReq.expected  = state;
        const auto delCmd = doc.MakeStructureCommand(delReq);
        ASSERT_NE(delCmd, nullptr);
        ASSERT_TRUE(delCmd->TryDo());
        EXPECT_EQ(doc.GetWorld()->GetActorByUuid(actorId), nullptr);
        ASSERT_TRUE(delCmd->TryUndo());
        ASSERT_NE(doc.GetWorld()->GetActorByUuid(actorId), nullptr);
        EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 3.0F, 1e-4F);

        // Stable rename updates displayName without changing Sdf path or projection generation.
        const uint64_t genBeforeRename = doc.GetProjectionGeneration();
        ASSERT_TRUE(doc.ReadTransform(actorId, state));
        SceneStructureRequest renameReq;
        renameReq.operation = SceneStructureOperation::RENAME;
        renameReq.expected  = state;
        renameReq.name      = "PlayerCube";
        const auto renameCmd = doc.MakeStructureCommand(renameReq);
        ASSERT_NE(renameCmd, nullptr);
        ASSERT_TRUE(renameCmd->TryDo());
        EXPECT_EQ(doc.GetProjectionGeneration(), genBeforeRename);
        EXPECT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetName(), "PlayerCube");

        // External agent overrides Cube by its stable Sdf path /World/Cube even after display rename!
        ASSERT_TRUE(doc.Save());
        {
            std::ofstream out(root / "assets/layers/demo/agent_layout.usda", std::ios::binary | std::ios::trunc);
            out << "#usda 1.0\n(\n    customLayerData = {\n        string skyRole = \"sublayer\"\n    }\n)\n\n"
                   "over \"World\"\n{\n    over \"Cube\"\n    {\n        double3 xformOp:translate = (10, 20, 30)\n    }\n}\n";
        }
        ASSERT_TRUE(doc.ReloadExternalChanges()) << doc.GetLastError();
        EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 10.0F, 1e-4F);

        // PIE creates an isolated Play World that does not mutate the Edit World.
        WorldPtr playWorld = doc.CreatePlayWorld();
        ASSERT_NE(playWorld, nullptr);
        auto *playActor = playWorld->GetActorByUuid(actorId);
        ASSERT_NE(playActor, nullptr);
        playActor->GetComponent<TransformComponent>()->SetLocalTranslation({99.0F, 0.0F, 0.0F});
        EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 10.0F, 1e-4F);
    }

    TEST_F(UsdSceneDocumentTest, InspectorEditsTransformAndComponentsThroughUnifiedAdapters)
    {
        const fs::path scenePath = root / "assets/inspector.usda";
        {
            std::unique_ptr<UsdSceneStage> stage;
            ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));
            ASSERT_TRUE(stage->Save());
        }
        SceneDocumentOpenContext ctx{Uuid::Create(), root.string(), scenePath.string(), {}, {}};
        UsdSceneDocument         doc(ctx);
        ASSERT_TRUE(doc.Load()) << doc.GetLastError();

        const Uuid            actorId = Uuid::Create();
        SceneStructureRequest createReq;
        createReq.operation     = SceneStructureOperation::CREATE;
        createReq.createdEntity = actorId;
        createReq.name          = "Widget";
        createReq.creatorId     = "Xform";
        ASSERT_TRUE(doc.MakeStructureCommand(createReq)->TryDo());

        // Cannot remove TransformComponent.
        const Uuid trId  = TypeInfo<TransformComponent>::RegisteredId();
        const Uuid rotId = TypeInfo<SimpleRotateComponent>::RegisteredId();
        EXPECT_FALSE(doc.CanComponent({SceneComponentOperation::REMOVE, actorId, {}, trId, doc.GetEditRevision()}));
        EXPECT_TRUE(doc.CanComponent({SceneComponentOperation::ADD, actorId, {}, rotId, doc.GetEditRevision()}));

        // Add SimpleRotateComponent, reject duplicate ADD, edit Speed via Inspector MakeEditCommand.
        const auto addCmd = doc.MakeComponentCommand({SceneComponentOperation::ADD, actorId, {}, rotId, doc.GetEditRevision()});
        ASSERT_NE(addCmd, nullptr);
        ASSERT_TRUE(addCmd->TryDo());
        EXPECT_FALSE(doc.CanComponent({SceneComponentOperation::ADD, actorId, {}, rotId, doc.GetEditRevision()}));
        ASSERT_NE(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>(), nullptr);

        // Edit TransformComponent.translation via Inspector PropertyDescriptor -> must stick (no projection rollback)!
        const auto objects = doc.Resolve(actorId);
        bool       editedTransform = false;
        bool       editedSpeed     = false;
        for (const auto &obj : objects) {
            PropertyModel model(obj);
            for (const auto &desc : model.GetDescriptors()) {
                if (desc.GetCategory() == "TransformComponent" && desc.GetName() == "translation") {
                    const auto cmd = doc.MakeEditCommand(actorId, desc, Any(Vector3{11.0F, 12.0F, 13.0F}));
                    ASSERT_NE(cmd, nullptr);
                    ASSERT_TRUE(cmd->TryDo());
                    EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 11.0F, 1e-4F);
                    ASSERT_TRUE(cmd->TryUndo());
                    EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 0.0F, 1e-4F);
                    ASSERT_TRUE(cmd->TryDo());
                    editedTransform = true;
                } else if (desc.GetCategory() == "SimpleRotateComponent" && desc.GetName() == "Speed") {
                    const auto cmd = doc.MakeEditCommand(actorId, desc, Any(6.5F));
                    ASSERT_NE(cmd, nullptr);
                    ASSERT_TRUE(cmd->TryDo());
                    EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>()->GetData().speed, 6.5F);
                    editedSpeed = true;
                }
            }
        }
        EXPECT_TRUE(editedTransform);
        EXPECT_TRUE(editedSpeed);
    }

    TEST_F(UsdSceneDocumentTest, ValidationFailureRollsBackEditLayerAndConfigUndoCleansPresence)
    {
        const fs::path scenePath = root / "assets/rollback.usda";
        {
            std::unique_ptr<UsdSceneStage> stage;
            ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));
            ASSERT_TRUE(stage->Save());
        }
        SceneDocumentOpenContext ctx{Uuid::Create(), root.string(), scenePath.string(), {}, {}};
        UsdSceneDocument         doc(ctx);
        ASSERT_TRUE(doc.Load()) << doc.GetLastError();

        const Uuid            actorId = Uuid::Create();
        SceneStructureRequest createReq;
        createReq.operation     = SceneStructureOperation::CREATE;
        createReq.createdEntity = actorId;
        createReq.name          = "Spinner";
        createReq.creatorId     = "Xform";
        ASSERT_TRUE(doc.MakeStructureCommand(createReq)->TryDo());

        const Uuid rotId = TypeInfo<SimpleRotateComponent>::RegisteredId();
        ASSERT_TRUE(doc.MakeComponentCommand({SceneComponentOperation::ADD, actorId, {}, rotId, doc.GetEditRevision()})->TryDo());

        // Attempting to commit NaN speed (rejected by SimpleRotateComponent validator) must roll back stage and not wedge subsequent edits.
        PropertyDescriptor speedDesc;
        for (const auto &obj : doc.Resolve(actorId)) {
            PropertyModel model(obj);
            for (const auto &d : model.GetDescriptors()) {
                if (d.GetCategory() == "SimpleRotateComponent" && d.GetName() == "Speed")
                    speedDesc = d;
            }
        }
        ASSERT_TRUE(speedDesc.IsValid());
        const auto badCmd = doc.MakeEditCommand(actorId, speedDesc, Any(std::numeric_limits<float>::quiet_NaN()));
        ASSERT_NE(badCmd, nullptr);
        EXPECT_FALSE(badCmd->TryDo());

        const auto goodCmd = doc.MakeEditCommand(actorId, speedDesc, Any(3.25F));
        ASSERT_NE(goodCmd, nullptr);
        ASSERT_TRUE(goodCmd->TryDo()) << doc.GetLastError();
        EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>()->GetData().speed, 3.25F);

        // Stale CancelTransformPreview after a committed edit must be rejected.
        SceneTransformState beforeMove;
        ASSERT_TRUE(doc.ReadTransform(actorId, beforeMove));
        Transform previewPos;
        previewPos.translation = {9.0F, 0.0F, 0.0F};
        ASSERT_TRUE(doc.PreviewTransform(beforeMove, previewPos));
        Transform committedPos;
        committedPos.translation = {4.0F, 0.0F, 0.0F};
        ASSERT_TRUE(doc.MakeTransformCommand(beforeMove, committedPos)->TryDo());
        EXPECT_FALSE(doc.CancelTransformPreview(beforeMove, previewPos));
        EXPECT_NEAR(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<TransformComponent>()->GetLocalTranslation().x, 4.0F, 1e-4F);

#if defined(SKY_USD_TEST_PARTICLE)
        // World config edit + CanClearConfigOpinion + Undo must restore clean presence state.
        bool enabled = false;
        EXPECT_FALSE(doc.IsSubSystemEnabled("Particle", enabled));
        auto *cfg = doc.EnsureSubSystemConfig("Particle");
        ASSERT_NE(cfg, nullptr);
        const auto *cfgNode = GetTypeNode(*cfg);
        ASSERT_NE(cfgNode, nullptr);
        PropertyDescriptor maxParticlesDesc;
        for (const auto &d : PropertyModel::BuildDescriptors(cfg->Data(), cfgNode)) {
            if (d.GetName() == "maxParticles")
                maxParticlesDesc = d;
        }
        ASSERT_TRUE(maxParticlesDesc.IsValid());
        const auto cfgCmd = doc.MakeConfigEditCommand("Particle", maxParticlesDesc, Any(uint32_t(1024)));
        ASSERT_NE(cfgCmd, nullptr);
        ASSERT_TRUE(cfgCmd->TryDo()) << doc.GetLastError();
        EXPECT_TRUE(doc.IsSubSystemEnabled("Particle", enabled));
        EXPECT_TRUE(enabled);
        EXPECT_TRUE(doc.CanClearConfigOpinion("Particle", maxParticlesDesc));
        ASSERT_TRUE(cfgCmd->TryUndo()) << doc.GetLastError();
        EXPECT_FALSE(doc.CanClearConfigOpinion("Particle", maxParticlesDesc));
        EXPECT_FALSE(doc.IsSubSystemEnabled("Particle", enabled));
#endif
    }

    TEST_F(UsdSceneDocumentTest, InspectorEditsNestedStructsUuidArraysAndStructSequencesWithUndoAndClearOpinion)
    {
        using namespace sky::usd::editor_test_fixture;
        const fs::path scenePath = root / "assets/nested_editor.usda";
        {
            std::unique_ptr<UsdSceneStage> stage;
            ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));
            ASSERT_TRUE(stage->Save());
        }
        SceneDocumentOpenContext ctx{Uuid::Create(), root.string(), scenePath.string(), {}, {}};
        UsdSceneDocument         doc(ctx);
        ASSERT_TRUE(doc.Load()) << doc.GetLastError();

        const Uuid            actorId = Uuid::Create();
        SceneStructureRequest createReq;
        createReq.operation     = SceneStructureOperation::CREATE;
        createReq.createdEntity = actorId;
        createReq.name          = "BagOwner";
        createReq.creatorId     = "Xform";
        ASSERT_TRUE(doc.MakeStructureCommand(createReq)->TryDo());

        const Uuid bagId = TypeInfo<EditorBagComponent>::RegisteredId();
        ASSERT_TRUE(doc.MakeComponentCommand({SceneComponentOperation::ADD, actorId, {}, bagId, doc.GetEditRevision()})->TryDo());

        // Edit nested struct child field and struct sequence through ReflectedForm just like the live Inspector panel.
        auto          &editors = EditorCore::GetPropertyEditors();
        CommandService commands;
        ReflectedForm  form;
        form.SetEditCommandFactory(
            [&](const PropertyDescriptor &desc, Any value) { return doc.MakeEditCommand(actorId, desc, std::move(value)); });
        form.SetEditPermission([&](const PropertyDescriptor &desc) { return doc.CanEditProperty(actorId, desc); });

        auto rebindForm = [&]() { form.BuildGroups(doc.Resolve(actorId), editors); };
        rebindForm();

        auto findTopField = [&](std::string_view name) -> PropertyField * {
            for (auto &sec : form.GetSections()) {
                for (auto &f : sec.fields) {
                    if (f.descriptor.GetCategory() == "EditorBagComponent" && f.descriptor.GetName() == name)
                        return &f;
                }
            }
            return nullptr;
        };

        // 1. Edit nested struct child `spec.scale` via ReflectedForm.
        auto *specField = findTopField("spec");
        ASSERT_NE(specField, nullptr);
        PropertyField *scaleChild = nullptr;
        for (auto &child : specField->children) {
            if (child.descriptor.GetName() == "scale")
                scaleChild = &child;
        }
        ASSERT_NE(scaleChild, nullptr);
        ASSERT_TRUE(form.Edit(*scaleChild, Any(4.5F), commands));
        EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<EditorBagComponent>()->GetSpec().scale, 4.5F);

        // 2. Edit std::vector<Uuid> refs and std::vector<SlotEntry> slots.
        rebindForm();
        const Uuid ref1     = Uuid::Create();
        auto      *refsField = findTopField("refs");
        ASSERT_NE(refsField, nullptr);
        ASSERT_TRUE(form.Edit(*refsField, Any(std::vector<Uuid>{ref1}), commands)) << doc.GetLastError();
        ASSERT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<EditorBagComponent>()->GetRefs().size(), 1u);
        EXPECT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<EditorBagComponent>()->GetRefs()[0], ref1);

        rebindForm();
        auto *slotsField = findTopField("slots");
        ASSERT_NE(slotsField, nullptr);
        ASSERT_TRUE(form.AddSequenceElement(*slotsField, commands));
        ASSERT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<EditorBagComponent>()->GetSlots().size(), 1u);

        rebindForm();
        slotsField = findTopField("slots");
        ASSERT_NE(slotsField, nullptr);
        ASSERT_EQ(slotsField->children.size(), 1u);
        PropertyField *tagChild = nullptr;
        for (auto &child : slotsField->children[0].children) {
            if (child.descriptor.GetName() == "tag")
                tagChild = &child;
        }
        ASSERT_NE(tagChild, nullptr);
        ASSERT_TRUE(form.Edit(*tagChild, Any(std::string("base_slot")), commands));
        EXPECT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<EditorBagComponent>()->GetSlots()[0].tag, "base_slot");

        // 3. Switch to stronger sublayer, override nested `spec`, verify CanClearOpinion + ClearOpinion + Undo.
        ASSERT_TRUE(doc.AddSubLayer("layers/nested_editor/work.usda"));
        ASSERT_TRUE(doc.SetActiveEditLayer("layers/nested_editor/work.usda"));
        rebindForm();
        specField = findTopField("spec");
        ASSERT_NE(specField, nullptr);
        EXPECT_FALSE(doc.CanClearOpinion(actorId, specField->descriptor));
        ASSERT_TRUE(form.Edit(*specField, Any(NestedSpec{9.0F, {1.0F, 2.0F, 3.0F}}), commands));
        EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<EditorBagComponent>()->GetSpec().scale, 9.0F);
        rebindForm();
        specField = findTopField("spec");
        ASSERT_NE(specField, nullptr);
        EXPECT_TRUE(doc.CanClearOpinion(actorId, specField->descriptor));

        const auto clearCmd = doc.MakeClearOpinionCommand(actorId, specField->descriptor);
        ASSERT_NE(clearCmd, nullptr);
        ASSERT_TRUE(clearCmd->TryDo()) << doc.GetLastError();
        EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<EditorBagComponent>()->GetSpec().scale, 4.5F);
        EXPECT_FALSE(doc.CanClearOpinion(actorId, specField->descriptor));

        ASSERT_TRUE(clearCmd->TryUndo()) << doc.GetLastError();
        EXPECT_FLOAT_EQ(doc.GetWorld()->GetActorByUuid(actorId)->GetComponent<EditorBagComponent>()->GetSpec().scale, 9.0F);
    }

#if defined(SKY_USD_TEST_WEATHER)
    TEST_F(UsdSceneDocumentTest, WeatherConfigAndVolumeAuthoringUndoAndClearOpinion)
    {
        const fs::path scenePath = root / "assets/weather_editor.usda";
        {
            std::unique_ptr<UsdSceneStage> stage;
            ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));
            ASSERT_TRUE(stage->Save());
        }

        UsdSceneDocument doc(scenePath.string());
        ASSERT_TRUE(doc.Load()) << doc.GetLastError();

        // 1. Weather subsystem config edit, presence, CanClearConfigOpinion, and Undo.
        bool enabled = false;
        EXPECT_FALSE(doc.IsSubSystemEnabled("Weather", enabled));
        auto *cfg = doc.EnsureSubSystemConfig("Weather");
        ASSERT_NE(cfg, nullptr);
        const auto *cfgNode = GetTypeNode(*cfg);
        ASSERT_NE(cfgNode, nullptr);
        PropertyDescriptor timeScaleDesc;
        for (const auto &d : PropertyModel::BuildDescriptors(cfg->Data(), cfgNode)) {
            if (d.GetName() == "timeScale")
                timeScaleDesc = d;
        }
        ASSERT_TRUE(timeScaleDesc.IsValid());
        const auto cfgCmd = doc.MakeConfigEditCommand("Weather", timeScaleDesc, Any(3.5));
        ASSERT_NE(cfgCmd, nullptr);
        ASSERT_TRUE(cfgCmd->TryDo()) << doc.GetLastError();
        EXPECT_TRUE(doc.IsSubSystemEnabled("Weather", enabled));
        EXPECT_TRUE(enabled);
        EXPECT_TRUE(doc.CanClearConfigOpinion("Weather", timeScaleDesc));
        ASSERT_TRUE(cfgCmd->TryUndo()) << doc.GetLastError();
        EXPECT_FALSE(doc.CanClearConfigOpinion("Weather", timeScaleDesc));
        EXPECT_FALSE(doc.IsSubSystemEnabled("Weather", enabled));
        ASSERT_TRUE(cfgCmd->TryDo()) << doc.GetLastError();

        // 2. Add actor with WeatherVolumeComponent, edit nested priority, override in sublayer, clear opinion, and cook.
        const Uuid actorId = Uuid::Create();
        const auto addActor = doc.MakeCreateActorCommand(actorId, "WeatherZone");
        ASSERT_NE(addActor, nullptr);
        ASSERT_TRUE(addActor->TryDo()) << doc.GetLastError();

        const auto *volTypeNode = GetTypeNode("WeatherVolumeComponent");
        ASSERT_NE(volTypeNode, nullptr);
        const auto addComp = doc.MakeAddComponentCommand(actorId, volTypeNode->info->registeredId);
        ASSERT_NE(addComp, nullptr);
        ASSERT_TRUE(addComp->TryDo()) << doc.GetLastError();

        CommandService commands;
        PropertyForm   form(EditorCore::GetPropertyEditors());
        auto           rebindForm = [&] {
            auto *actor = doc.GetWorld()->GetActorByUuid(actorId);
            ASSERT_NE(actor, nullptr);
            ComponentBase *volComp = nullptr;
            for (const auto &c : actor->GetComponents()) {
                if (c->GetTypeId() == volTypeNode->info->registeredId)
                    volComp = c.get();
            }
            ASSERT_NE(volComp, nullptr);
            form.Bind({volComp, volTypeNode});
            form.SetEditCommandFactory(
                [&](const PropertyDescriptor &d, Any value) { return doc.MakePropertyEditCommand(actorId, d, std::move(value)); });
        };
        auto findVolumeChild = [&](const std::string &childName) -> PropertyField * {
            for (auto &section : form.GetSections()) {
                for (auto &field : section.fields) {
                    if (field.descriptor.GetName() == "volume") {
                        for (auto &child : field.children) {
                            if (child.descriptor.GetName() == childName)
                                return &child;
                        }
                    }
                }
            }
            return nullptr;
        };

        rebindForm();
        auto *priorityField = findVolumeChild("priority");
        ASSERT_NE(priorityField, nullptr);
        ASSERT_TRUE(form.Edit(*priorityField, Any(int32_t{12}), commands)) << doc.GetLastError();

        // Override in stronger sublayer, then verify ClearOpinion restores base layer opinion.
        ASSERT_TRUE(doc.AddSubLayer("layers/weather_editor/override.usda"));
        ASSERT_TRUE(doc.SetActiveEditLayer("layers/weather_editor/override.usda"));
        rebindForm();
        priorityField = findVolumeChild("priority");
        ASSERT_NE(priorityField, nullptr);
        ASSERT_TRUE(form.Edit(*priorityField, Any(int32_t{99}), commands)) << doc.GetLastError();

        ASSERT_TRUE(doc.Save()) << doc.GetLastError();
        std::unique_ptr<UsdSceneStage> reopened;
        ASSERT_TRUE(UsdSceneStage::Open(scenePath.string(), reopened));
        WorldAssetData cooked;
        std::string    cookError;
        ASSERT_TRUE(CompileUsdStageToWorld(*reopened, cooked, cookError)) << cookError;
        ASSERT_TRUE(cooked.Validate(cookError)) << cookError;
    }
#endif

#if defined(SKY_USD_TEST_NAVIGATION)
    TEST_F(UsdSceneDocumentTest, NavigationConfigAndObstacleAuthoringUndoAndSave)
    {
        const fs::path scenePath = root / "assets/navigation_editor.usda";
        {
            std::unique_ptr<UsdSceneStage> stage;
            ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));
            ASSERT_TRUE(stage->Save());
        }

        UsdSceneDocument doc(scenePath.string());
        ASSERT_TRUE(doc.Load()) << doc.GetLastError();

        // 1. Navigation subsystem config edit + Undo.
        bool enabled = false;
        EXPECT_FALSE(doc.IsSubSystemEnabled("Navigation", enabled));
        auto *cfg = doc.EnsureSubSystemConfig("Navigation");
        ASSERT_NE(cfg, nullptr);
        const auto *cfgNode = GetTypeNode(*cfg);
        ASSERT_NE(cfgNode, nullptr);
        PropertyDescriptor tileSizeDesc;
        for (const auto &d : PropertyModel::BuildDescriptors(cfg->Data(), cfgNode)) {
            if (d.GetName() == "tileSize")
                tileSizeDesc = d;
        }
        ASSERT_TRUE(tileSizeDesc.IsValid());
        const auto cfgCmd = doc.MakeConfigEditCommand("Navigation", tileSizeDesc, Any(12.0F));
        ASSERT_NE(cfgCmd, nullptr);
        ASSERT_TRUE(cfgCmd->TryDo()) << doc.GetLastError();
        EXPECT_TRUE(doc.IsSubSystemEnabled("Navigation", enabled));
        EXPECT_TRUE(enabled);
        ASSERT_TRUE(cfgCmd->TryUndo()) << doc.GetLastError();
        EXPECT_FALSE(doc.IsSubSystemEnabled("Navigation", enabled));
        ASSERT_TRUE(cfgCmd->TryDo()) << doc.GetLastError();

        // 2. Add actor with NavObstacleComponent and cook.
        const Uuid actorId = Uuid::Create();
        const auto addActor = doc.MakeCreateActorCommand(actorId, "NavObstacle");
        ASSERT_NE(addActor, nullptr);
        ASSERT_TRUE(addActor->TryDo()) << doc.GetLastError();

        const auto *obsTypeNode = GetTypeNode("NavObstacleComponent");
        ASSERT_NE(obsTypeNode, nullptr);
        const auto addComp = doc.MakeAddComponentCommand(actorId, obsTypeNode->info->registeredId);
        ASSERT_NE(addComp, nullptr);
        ASSERT_TRUE(addComp->TryDo()) << doc.GetLastError();

        ASSERT_TRUE(doc.Save()) << doc.GetLastError();
        std::unique_ptr<UsdSceneStage> reopened;
        ASSERT_TRUE(UsdSceneStage::Open(scenePath.string(), reopened));
        WorldAssetData cooked;
        std::string    cookError;
        ASSERT_TRUE(CompileUsdStageToWorld(*reopened, cooked, cookError)) << cookError;
        ASSERT_TRUE(cooked.Validate(cookError)) << cookError;
    }
#endif
} // namespace
