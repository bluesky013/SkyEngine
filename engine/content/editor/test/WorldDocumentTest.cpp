//
// Created on 2026/10/07.
//

#include "ReflectionTestEnvironment.h"
#include <content/editor/WorldDocument.h>
#include <content/editor/WorldEditorState.h>
#include <editor/core/EditorCore.h>
#include <editor/core/command/CommandService.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>

using namespace sky::editor;

TEST(WorldDocumentTest, EnableDisableAndSaveRoundTrip)
{
    sky::WorldSubSystemRegistration registration;
    registration.factory = [](sky::World &, const sky::Any &) { return std::make_unique<sky::IWorldSubSystem>(); };
    ASSERT_TRUE(sky::WorldSubSystemRegistry::Get().Register(sky::Name("Navigation"), std::move(registration)));
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "sky_world_document_test.world";
    std::error_code             ec;
    std::filesystem::remove(path, ec);

    {
        WorldDocument document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
        EXPECT_TRUE(document.SetSubSystemEnabled("Navigation", true));
        EXPECT_TRUE(document.SetSubSystemEnabled("Physics", false));
        EXPECT_TRUE(document.IsDirty());
        EXPECT_TRUE(document.Save());
        EXPECT_FALSE(document.IsDirty());
    }

    {
        WorldDocument document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
        EXPECT_TRUE(document.Load());
        bool enabled = false;
        ASSERT_TRUE(document.IsSubSystemEnabled("Navigation", enabled));
        EXPECT_TRUE(enabled);
        ASSERT_TRUE(document.IsSubSystemEnabled("Physics", enabled));
        EXPECT_FALSE(enabled);
        EXPECT_FALSE(document.IsDirty());
    }

    std::filesystem::remove(path, ec);
    sky::WorldSubSystemRegistry::Get().Unregister(sky::Name("Navigation"));
}

TEST(WorldDocumentTest, CreatePlayWorldDuplicates)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "sky_world_play_test.world";
    std::error_code             ec;
    std::filesystem::remove(path, ec);

    WorldDocument document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    sky::World   *edit = document.GetWorld();
    ASSERT_NE(edit, nullptr);
    edit->CreateActor("A");
    edit->CreateActor("B");
    ASSERT_EQ(edit->GetActors().size(), 2u);

    sky::WorldPtr play = document.CreatePlayWorld();
    ASSERT_NE(play, nullptr);
    EXPECT_NE(play.Get(), edit);
    EXPECT_EQ(play->GetActors().size(), 2u);
    EXPECT_EQ(edit->GetActors().size(), 2u); // edit world unchanged

    std::filesystem::remove(path, ec);
}

TEST(WorldDocumentTest, DefaultCommandServiceOwnsCommittedTransformNotifications)
{
    auto &commands = EditorCore::GetCommandService();
    auto &changes  = EditorCore::GetPropertyChanges();
    commands.Clear();
    struct ClearHistory {
        CommandService &commands;
        ~ClearHistory()
        {
            commands.Clear();
        }
    } clear{commands};
    WorldDocument       document("notification.world", WorldDocument::Access::LEGACY_EDITABLE);
    auto               *actor = document.GetWorld()->CreateActor("Actor");
    SceneTransformState expected;
    ASSERT_TRUE(document.ReadTransform(actor->GetUuid(), expected));
    auto after          = expected.local;
    after.translation   = {1, 2, 3};
    const auto revision = changes.GetRevision();
    ASSERT_TRUE(commands.Execute(document.MakeTransformCommand(expected, after)));
    EXPECT_EQ(changes.GetRevision(), revision + 1);
    ASSERT_TRUE(commands.Undo());
    EXPECT_EQ(changes.GetRevision(), revision + 2);
    ASSERT_TRUE(commands.Redo());
    EXPECT_EQ(changes.GetRevision(), revision + 3);
    EXPECT_FALSE(commands.Execute(document.MakeTransformCommand(expected, after)));
    EXPECT_EQ(changes.GetRevision(), revision + 3);
}

namespace {
    struct DocumentTestConfig {
        float gravity = -9;
        bool  SetGravity(float value)
        {
            if (!std::isfinite(value) || value > 0)
                return false;
            gravity = value;
            return true;
        }
        float GetGravity() const
        {
            return gravity;
        }
    };
    struct DocumentTestSystem : sky::IWorldSubSystem {
        float gravity = 0;
    };
    const auto *configMetadata = sky::editor::test::AddReflectionEnvironment([] {
        sky::SerializationContext::Get()
            ->Register<DocumentTestConfig>("DocumentTestConfig")
            .Member<&DocumentTestConfig::SetGravity, &DocumentTestConfig::GetGravity>("gravity");
    });
    class WorldConfigCommandTest : public testing::Test {
    protected:
        void SetUp() override
        {
            sky::WorldSubSystemRegistration registration;
            registration.configType        = sky::TypeInfoObj<DocumentTestConfig>::Get()->RtInfo();
            registration.makeDefaultConfig = [] { return sky::Any(std::in_place_type<DocumentTestConfig>); };
            registration.factory           = [](sky::World &, const sky::Any &value) -> std::unique_ptr<sky::IWorldSubSystem> {
                auto system = std::make_unique<DocumentTestSystem>();
                if (const auto *config = value.GetAsConst<DocumentTestConfig>())
                    system->gravity = config->gravity;
                return system;
            };
            ASSERT_TRUE(sky::WorldSubSystemRegistry::Get().Register(sky::Name("DocConfig"), std::move(registration)));
        }
        void TearDown() override
        {
            sky::WorldSubSystemRegistry::Get().Unregister(sky::Name("DocConfig"));
        }
        PropertyDescriptor Property(WorldDocument &document)
        {
            auto       *value = document.EnsureSubSystemConfig("DocConfig");
            const auto *node  = sky::GetTypeNode(*value);
            return {value->Data(), &node->members.at("gravity"), "gravity", ""};
        }
    };
} // namespace

TEST_F(WorldConfigCommandTest, ConfigurationHistoryResolvesAfterVectorGrowthAndRejectsFailedSetter)
{
    WorldDocument  document("", WorldDocument::Access::LEGACY_EDITABLE);
    CommandService commands;
    auto           property = Property(document);
    ASSERT_TRUE(commands.Execute(document.MakeConfigEditCommand("DocConfig", property, sky::Any(-3.f))));
    for (int i = 0; i < 256; ++i)
        document.SetSubSystemEnabled("Extra" + std::to_string(i), false);
    ASSERT_TRUE(commands.Undo());
    EXPECT_FLOAT_EQ(document.EnsureSubSystemConfig("DocConfig")->GetAs<DocumentTestConfig>()->gravity, -9.f);
    ASSERT_TRUE(commands.Redo());
    EXPECT_FLOAT_EQ(document.EnsureSubSystemConfig("DocConfig")->GetAs<DocumentTestConfig>()->gravity, -3.f);
    EXPECT_FALSE(commands.Execute(document.MakeConfigEditCommand("DocConfig", Property(document), sky::Any(5.f))));
    EXPECT_EQ(commands.GetUndoCount(), 1u);
    EXPECT_FLOAT_EQ(document.EnsureSubSystemConfig("DocConfig")->GetAs<DocumentTestConfig>()->gravity, -3.f);
}

TEST_F(WorldConfigCommandTest, SettingsAndDisableApplyToNextPlayAndEnableIsUndoable)
{
    WorldDocument  document("", WorldDocument::Access::LEGACY_EDITABLE);
    CommandService commands;
    ASSERT_TRUE(commands.Execute(document.MakeSubSystemEnabledCommand("DocConfig", true)));
    auto property = Property(document);
    ASSERT_TRUE(commands.Execute(document.MakeConfigEditCommand("DocConfig", property, sky::Any(-3.f))));
    auto first = document.CreatePlayWorld();
    ASSERT_TRUE(first);
    const auto *system = static_cast<DocumentTestSystem *>(first->GetSubSystem(sky::Name("DocConfig")));
    ASSERT_NE(system, nullptr);
    EXPECT_FLOAT_EQ(system->gravity, -3.f);
    ASSERT_TRUE(commands.Execute(document.MakeSubSystemEnabledCommand("DocConfig", false)));
    auto second = document.CreatePlayWorld();
    ASSERT_TRUE(second);
    EXPECT_EQ(second->GetSubSystem(sky::Name("DocConfig")), nullptr);
    EXPECT_FLOAT_EQ(system->gravity, -3.f);
    ASSERT_TRUE(commands.Undo());
    ASSERT_TRUE(commands.Undo());
    ASSERT_TRUE(commands.Undo());
    bool enabled = false;
    EXPECT_FALSE(document.IsSubSystemEnabled("DocConfig", enabled));
    ASSERT_TRUE(commands.Redo());
    ASSERT_TRUE(commands.Redo());
    EXPECT_FLOAT_EQ(document.EnsureSubSystemConfig("DocConfig")->GetAs<DocumentTestConfig>()->gravity, -3.f);
}

TEST_F(WorldConfigCommandTest, ReloadInvalidatesOldConfigCommands)
{
    const auto     path = std::filesystem::temp_directory_path() / ("world-config-" + sky::Uuid::Create().ToString() + ".world");
    WorldDocument  document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    CommandService commands;
    auto           property = Property(document);
    ASSERT_TRUE(commands.Execute(document.MakeConfigEditCommand("DocConfig", property, sky::Any(-3.f))));
    ASSERT_TRUE(document.Save());
    ASSERT_TRUE(document.Load());
    EXPECT_FALSE(commands.Undo());
    EXPECT_FLOAT_EQ(document.EnsureSubSystemConfig("DocConfig")->GetAs<DocumentTestConfig>()->gravity, -3.f);
    std::error_code error;
    std::filesystem::remove(path, error);
}

TEST(WorldDocumentTest, MissingSubsystemBlocksLoadAndPlayWithoutReplacingDocument)
{
    const auto    path = std::filesystem::temp_directory_path() / ("world-missing-" + sky::Uuid::Create().ToString() + ".world");
    WorldDocument document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    document.SetSubSystemEnabled("UnregisteredPlugin", true);
    auto *before = document.GetWorld();
    ASSERT_TRUE(document.Save());
    EXPECT_FALSE(document.Load());
    EXPECT_EQ(document.GetWorld(), before);
    EXPECT_FALSE(document.CreatePlayWorld());
    EXPECT_NE(document.GetLastError().find("UnregisteredPlugin"), std::string::npos);
    std::error_code error;
    std::filesystem::remove(path, error);
}

TEST(WorldDocumentTest, SceneTransformCommandsPreserveLegacyUndoAndRejectStaleRevision)
{
    WorldDocument       document("", WorldDocument::Access::LEGACY_EDITABLE);
    auto               *actor = document.GetWorld()->CreateActor("Editable");
    SceneTransformState initial;
    ASSERT_TRUE(document.ReadTransform(actor->GetUuid(), initial));
    sky::Transform after = initial.local;
    after.translation    = {1, 2, 3};
    CommandService commands;
    auto           stale = document.MakeTransformCommand(initial, after);
    ASSERT_TRUE(commands.Execute(document.MakeTransformCommand(initial, after)));
    EXPECT_TRUE(document.IsDirty());
    EXPECT_EQ(actor->GetComponent<sky::TransformComponent>()->GetLocalTransform().translation, after.translation);
    EXPECT_FALSE(stale->TryDo());
    ASSERT_TRUE(commands.Undo());
    EXPECT_EQ(actor->GetComponent<sky::TransformComponent>()->GetLocalTransform().translation, initial.local.translation);
    ASSERT_TRUE(commands.Redo());
    EXPECT_EQ(actor->GetComponent<sky::TransformComponent>()->GetLocalTransform().translation, after.translation);
    EXPECT_TRUE(document.AllowsStructuralEditing());
    EXPECT_TRUE(document.AllowsDirectWorldEditing());
    EXPECT_TRUE(document.AllowsWorldConfiguration());
    EXPECT_FALSE(document.CanEditTransform(actor->GetUuid(), SceneTransformOperation::END));
    EXPECT_FALSE(document.MakeClearTransformCommand(initial));
    for (const auto operation : {SceneTransformOperation::TRANSLATE, SceneTransformOperation::ROTATE, SceneTransformOperation::SCALE,
                                 SceneTransformOperation::END, static_cast<SceneTransformOperation>(UINT32_MAX)}) {
        EXPECT_FALSE(document.MakeClearTransformCommand(initial, operation));
        EXPECT_FALSE(document.GetLastError().empty());
    }
}

TEST(WorldDocumentTest, TransformBatchRejectsInvalidDescendantsAndPreviewCancelPreservesHistory)
{
    WorldDocument document("", WorldDocument::Access::LEGACY_EDITABLE);
    auto         *parent = document.GetWorld()->CreateActor("Parent")->GetComponent<sky::TransformComponent>();
    auto         *child  = document.GetWorld()->CreateActor("Child")->GetComponent<sky::TransformComponent>();
    child->SetLocalTranslation({2, 0, 0});
    child->SetLocalScale({2, 2, 2});
    child->SetParentPreserveLocal(parent);
    SceneTransformState initial;
    ASSERT_TRUE(document.ReadTransform(parent->GetActor()->GetUuid(), initial));
    const auto childBefore = child->GetWorldTransform();
    auto       invalid     = initial.local;
    invalid.scale          = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    EXPECT_FALSE(document.PreviewTransform(initial, invalid));
    EXPECT_TRUE(SameSceneTransform(parent->GetLocalTransform(), initial.local));
    EXPECT_TRUE(SameSceneTransform(child->GetWorldTransform(), childBefore));
    CommandService commands;
    EXPECT_FALSE(commands.Execute(document.MakeTransformCommand(initial, invalid)));
    EXPECT_EQ(commands.GetUndoCount(), 0U);
    EXPECT_EQ(document.GetEditRevision(), initial.revision);
    EXPECT_FALSE(document.IsDirty());
    auto preview        = initial.local;
    preview.translation = {3, 0, 0};
    ASSERT_TRUE(document.PreviewTransform(initial, preview));
    EXPECT_FLOAT_EQ(child->GetWorldTransform().translation.x, 5);
    EXPECT_FALSE(document.IsDirty());
    EXPECT_EQ(document.GetEditRevision(), initial.revision);
    EXPECT_FALSE(document.CancelTransformPreview(initial, initial.local));
    EXPECT_TRUE(SameSceneTransform(parent->GetLocalTransform(), preview));
    ASSERT_TRUE(document.CancelTransformPreview(initial, preview));
    EXPECT_TRUE(SameSceneTransform(parent->GetLocalTransform(), initial.local));
    EXPECT_TRUE(SameSceneTransform(child->GetWorldTransform(), childBefore));
    EXPECT_FALSE(document.IsDirty());
    EXPECT_EQ(commands.GetUndoCount(), 0U);
}

TEST(WorldDocumentTest, TransformEventsSeeCompleteCpuAndHistoryBeforeReentrantHistoryClear)
{
    WorldDocument document("", WorldDocument::Access::LEGACY_EDITABLE);
    auto         *parent = document.GetWorld()->CreateActor("Parent")->GetComponent<sky::TransformComponent>();
    auto         *child  = document.GetWorld()->CreateActor("Child")->GetComponent<sky::TransformComponent>();
    child->SetLocalTranslation({2, 0, 0});
    child->SetParentPreserveLocal(parent);
    SceneTransformState initial;
    ASSERT_TRUE(document.ReadTransform(parent->GetActor()->GetUuid(), initial));
    CommandService commands;
    class Observer final : public sky::ITransformEvent {
    public:
        void OnTransformChanged(const sky::Transform &, const sky::Transform &) override
        {
            callback();
        }
        std::function<void()> callback;
    } observer;
    sky::EventBinder<sky::ITransformEvent> binder;
    binder.Bind(&observer, parent->GetActor());
    size_t calls = 0, expectedUndo = 1, expectedRedo = 0;
    float  expectedTranslation = 3;
    bool   clearHistory        = false;
    observer.callback          = [&] {
        ++calls;
        EXPECT_TRUE(document.IsDirty());
        EXPECT_EQ(commands.GetUndoCount(), expectedUndo);
        EXPECT_EQ(commands.GetRedoCount(), expectedRedo);
        EXPECT_FLOAT_EQ(parent->GetLocalTranslation().x, expectedTranslation);
        EXPECT_FLOAT_EQ(child->GetWorldTransform().translation.x, expectedTranslation + 2);
        if (clearHistory)
            commands.Clear();
    };
    auto changed        = initial.local;
    changed.translation = {3, 0, 0};
    ASSERT_TRUE(commands.Execute(document.MakeTransformCommand(initial, changed)));
    EXPECT_EQ(calls, 1U);
    expectedUndo        = 0;
    expectedRedo        = 1;
    expectedTranslation = 0;
    ASSERT_TRUE(commands.Undo());
    EXPECT_EQ(calls, 2U);
    expectedUndo        = 1;
    expectedRedo        = 0;
    expectedTranslation = 3;
    clearHistory        = true;
    ASSERT_TRUE(commands.Redo());
    EXPECT_EQ(calls, 3U);
    EXPECT_EQ(commands.GetUndoCount(), 0U);
}

TEST(SceneDocumentTest, ClearCompatibilityBridgeOnlyDispatchesTranslation)
{
    class LegacyClearDocument final : public SceneDocument {
    public:
        using SceneDocument::MakeClearTransformCommand;
        LegacyClearDocument() : SceneDocument("")
        {
        }
        sky::World *GetWorld() const override
        {
            return nullptr;
        }
        sky::WorldPtr CreatePlayWorld() override
        {
            return {};
        }
        const std::string &GetLastError() const override
        {
            return error;
        }
        UndoCommandPtr MakeClearTransformCommand(const SceneTransformState &) override
        {
            ++calls;
            class Command final : public UndoCommand {
            public:
                void Do() override
                {
                }
                void Undo() override
                {
                }
            };
            return std::make_unique<Command>();
        }
        unsigned    calls = 0;
        std::string error;
    } document;
    SceneTransformState state;
    EXPECT_TRUE(document.MakeClearTransformCommand(state, SceneTransformOperation::TRANSLATE));
    EXPECT_EQ(document.calls, 1U);
    for (const auto operation : {SceneTransformOperation::ROTATE, SceneTransformOperation::SCALE, SceneTransformOperation::END,
                                 static_cast<SceneTransformOperation>(UINT32_MAX)})
        EXPECT_FALSE(document.MakeClearTransformCommand(state, operation));
    EXPECT_EQ(document.calls, 1U);
}

TEST(WorldDocumentTest, TransformHistoryFailsAfterDocumentDestruction)
{
    CommandService commands;
    {
        WorldDocument       document("", WorldDocument::Access::LEGACY_EDITABLE);
        const auto         *actor = document.GetWorld()->CreateActor("Transient document");
        SceneTransformState state;
        ASSERT_TRUE(document.ReadTransform(actor->GetUuid(), state));
        sky::Transform value = state.local;
        value.translation.x  = 2;
        ASSERT_TRUE(commands.Execute(document.MakeTransformCommand(state, value)));
    }
    EXPECT_FALSE(commands.Undo());
    EXPECT_EQ(commands.GetUndoCount(), 1U);
}

TEST(WorldDocumentTest, DetachedTransformParentRejectsReadWithoutOverwritingOutput)
{
    WorldDocument document("", WorldDocument::Access::LEGACY_EDITABLE);
    auto         *actor     = document.GetWorld()->CreateActor("Invalid parent");
    auto         *transform = actor->GetComponent<sky::TransformComponent>();
    ASSERT_NE(transform, nullptr);
    sky::TransformComponent detached;
    transform->SetParentPreserveLocal(&detached);
    SceneTransformState state;
    state.entity            = sky::Uuid::Create();
    state.revision          = 91;
    state.local.translation = {3, 4, 5};
    const auto preserved    = state;
    EXPECT_FALSE(document.ReadTransform(actor->GetUuid(), state));
    EXPECT_EQ(state.entity, preserved.entity);
    EXPECT_EQ(state.revision, preserved.revision);
    EXPECT_EQ(state.local.translation, preserved.local.translation);
    transform->SetParentPreserveLocal(nullptr);
    EXPECT_TRUE(document.ReadTransform(actor->GetUuid(), state));
}

TEST(WorldDocumentTest, ReadOnlyLegacyDocumentRejectsSaveAndEveryEditingEntry)
{
    std::error_code temporaryError;
    const auto      temporary = std::filesystem::temp_directory_path(temporaryError);
    ASSERT_FALSE(temporaryError);
    const auto path   = temporary / ("readonly-world-" + sky::Uuid::Create().ToString() + ".world");
    const auto entity = sky::Uuid::Create();
    {
        WorldDocument editable(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
        auto          actor = std::make_unique<sky::Actor>(entity);
        actor->AddComponent<sky::TransformComponent>();
        editable.GetWorld()->AttachToWorld(std::move(actor));
        ASSERT_TRUE(editable.Save());
    }
    std::ifstream     input(path, std::ios::binary);
    const std::string original((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    input.close();
    WorldDocument document(path.string());
    ASSERT_TRUE(document.Load());
    EXPECT_TRUE(document.IsReadOnly());
    EXPECT_FALSE(document.AllowsStructuralEditing());
    EXPECT_FALSE(document.AllowsDirectWorldEditing());
    EXPECT_FALSE(document.AllowsWorldConfiguration());
    sky::editor::SceneTransformState state;
    ASSERT_TRUE(document.ReadTransform(entity, state));
    auto changed          = state.local;
    changed.translation.x = 7;
    EXPECT_FALSE(document.CanEditTransform(entity, sky::editor::SceneTransformOperation::TRANSLATE));
    EXPECT_EQ(document.MakeTransformCommand(state, changed), nullptr);
    EXPECT_FALSE(document.PreviewTransform(state, changed));
    EXPECT_FALSE(document.CancelTransformPreview(state, changed));
    EXPECT_FALSE(document.SetSubSystemEnabled("readonly", true));
    EXPECT_FALSE(document.RemoveSubSystem("readonly"));
    EXPECT_EQ(document.EnsureSubSystemConfig("readonly"), nullptr);
    EXPECT_EQ(document.MakeSubSystemEnabledCommand("readonly", true), nullptr);
    EXPECT_EQ(document.MakeConfigEditCommand("readonly", {}, {}), nullptr);
    EXPECT_FALSE(document.Save());
    EXPECT_FALSE(document.GetLastError().empty());
    EXPECT_FALSE(document.IsDirty());
    std::ifstream after(path, std::ios::binary);
    EXPECT_EQ(std::string((std::istreambuf_iterator<char>(after)), std::istreambuf_iterator<char>()), original);
    after.close();
    std::error_code error;
    std::filesystem::remove(path, error);
    EXPECT_FALSE(error);
}

TEST(WorldDocumentTest, DetachingUnrelatedActorPreservesSelectionWhileDetachingSelectedPrunesIt)
{
    WorldDocument    document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editorState(selection);
    editorState.Bind(&document);

    auto *actorA = document.GetWorld()->CreateActor("SelectedA");
    auto *actorB = document.GetWorld()->CreateActor("SelectedB");
    auto *actorC = document.GetWorld()->CreateActor("StreamingCellActor");
    ASSERT_NE(actorA, nullptr);
    ASSERT_NE(actorB, nullptr);
    ASSERT_NE(actorC, nullptr);
    const sky::Uuid idA = actorA->GetUuid();
    const sky::Uuid idB = actorB->GetUuid();

    selection.SetSelection({{SelectionType::ENTITY, idA}, {SelectionType::ENTITY, idB}});
    uint32_t changeCount = 0;
    const auto cbId = selection.AddChangedCallback([&] { ++changeCount; });

    // Detaching an unselected actor (e.g. distant streaming cell unloading) must not clear or disturb selection.
    auto detachedC = document.GetWorld()->DetachFromWorld(actorC);
    ASSERT_NE(detachedC, nullptr);
    EXPECT_EQ(changeCount, 0u);
    ASSERT_EQ(selection.GetSelection().size(), 2u);
    EXPECT_EQ(selection.GetSelection()[0].id, idA);
    EXPECT_EQ(selection.GetSelection()[1].id, idB);

    // Detaching one selected actor removes only that actor from selection.
    auto detachedB = document.GetWorld()->DetachFromWorld(actorB);
    ASSERT_NE(detachedB, nullptr);
    EXPECT_EQ(changeCount, 1u);
    ASSERT_EQ(selection.GetSelection().size(), 1u);
    EXPECT_EQ(selection.GetSelection()[0].id, idA);

    // Detaching the last selected actor empties selection cleanly.
    auto detachedA = document.GetWorld()->DetachFromWorld(actorA);
    ASSERT_NE(detachedA, nullptr);
    EXPECT_EQ(changeCount, 2u);
    EXPECT_TRUE(selection.IsEmpty());

    selection.RemoveChangedCallback(cbId);
}
