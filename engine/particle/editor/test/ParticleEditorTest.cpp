#include <editor/ui/AssetViewProvider.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <particle/ParticleOps.h>
#include <particle/ParticleState.h>
#include <particle/editor/ParticleEditor.h>

#include <string_view>

using namespace sky;
using namespace sky::particle;
using namespace sky::particle::editor;

namespace {
    struct Storage {
        std::string text =
            R"({"schemaVersion":1,"emitters":[{"name":"sparks","simTarget":"CPU","capacity":16,"emitterUpdate":[{"type":"SpawnRateOp","params":{"rate":10}}],"particleSpawn":[{"type":"InitAttributesOp","params":{"lifetime":1}}],"solverUpdate":[{"type":"SolveForcesOp","params":{}}],"renderers":[{"type":"SpriteRendererConfig","params":{"blend":"ALPHA"}}]}]})";
        uint32_t              writes = 0u, cooks = 0u;
        bool                  fail = false;
        ParticleSourceStorage Bind()
        {
            return {[this](std::string &out) -> FileOperationStatus {
                        out = text;
                        return {};
                    },
                    [this](std::string_view value) -> FileOperationStatus {
                        ++writes;
                        if (fail)
                            return {FileOperationError::IOError, "Injected write failure"};
                        text = value;
                        return {};
                    },
                    [this](const Uuid &) { ++cooks; }};
        }
    };
} // namespace

TEST(ParticleEditorDocument, LoadsSavesAndMarksDirty)
{
    Storage          storage;
    ParticleDocument document(Uuid::Create(), storage.Bind());
    ASSERT_TRUE(document.Load()) << document.LastError();
    EXPECT_FALSE(document.IsDirty());
    ASSERT_EQ(document.Effect().emitters.size(), 1u);
    document.Effect().emitters.front().capacity = 32u;
    document.MarkEdited();
    EXPECT_TRUE(document.IsDirty());
    document.RequestSave();
    ASSERT_TRUE(document.FlushPendingSave());
    EXPECT_FALSE(document.IsDirty());
    EXPECT_EQ(storage.writes, 1u);
    EXPECT_EQ(storage.cooks, 1u);
}

TEST(ParticleEditorDocument, FailedSavePreservesDirtyWork)
{
    Storage          storage;
    ParticleDocument document(Uuid::Create(), storage.Bind());
    ASSERT_TRUE(document.Load()) << document.LastError();
    document.Effect().emitters.front().capacity = 64u;
    document.MarkEdited();
    storage.fail = true;
    document.RequestSave();
    EXPECT_FALSE(document.FlushPendingSave());
    EXPECT_TRUE(document.IsDirty());
    EXPECT_FALSE(document.LastError().empty());
}

TEST(ParticleEditorTypes, StageOpsAndStateAreReflectedForFormBinding)
{
    const auto *opNode = sky::GetTypeNode(TypeInfo<GravityForceOp>::RegisteredId());
    ASSERT_NE(opNode, nullptr);
    EXPECT_TRUE(opNode->members.contains("acceleration"));
    EXPECT_TRUE(opNode->members.contains("strength"));
    EXPECT_TRUE(opNode->members.contains("space"));

    const auto *spriteNode = sky::GetTypeNode(TypeInfo<SpriteRendererConfig>::RegisteredId());
    ASSERT_NE(spriteNode, nullptr);
    EXPECT_TRUE(spriteNode->members.contains("blend"));
    EXPECT_TRUE(spriteNode->members.contains("velocityStretch"));

    const auto *stateNode = sky::GetTypeNode(TypeInfo<ParticleState>::RegisteredId());
    ASSERT_NE(stateNode, nullptr);
    EXPECT_TRUE(stateNode->members.contains("position"));
    EXPECT_TRUE(stateNode->members.contains("velocity"));
}

TEST(ParticleEditorProvider, RegistersParticleEffectType)
{
    auto provider = CreateParticleViewProvider();
    ASSERT_TRUE(provider);
    EXPECT_TRUE(provider->UsesDocumentWindow());
    sky::editor::AssetViewProviderRegistry::Get()->Register("ParticleEffect", provider.get());
    EXPECT_EQ(sky::editor::AssetViewProviderRegistry::Get()->Find("ParticleEffect"), provider.get());
    sky::editor::AssetViewProviderRegistry::Get()->Unregister("ParticleEffect", provider.get());
}

TEST(ParticleEditorDocument, StructureEditsAndPropertiesShareStableUndoHistory)
{
    Storage          storage;
    ParticleDocument document(Uuid::Create(), storage.Bind());
    ASSERT_TRUE(document.Load()) << document.LastError();
    auto next                      = document.Effect();
    next.emitters.front().capacity = 32u;
    ASSERT_TRUE(document.Apply("Change capacity", next));
    auto second = next.emitters.front();
    second.name = Name("smoke");
    next.emitters.push_back(std::move(second));
    ASSERT_TRUE(document.Apply("Add emitter", next));
    ASSERT_EQ(document.Commands().GetUndoCount(), 2u);
    ASSERT_TRUE(document.Commands().Undo());
    EXPECT_EQ(document.Effect().emitters.size(), 1u);
    EXPECT_EQ(document.Effect().emitters.front().capacity, 32u);
    ASSERT_TRUE(document.Commands().Undo());
    EXPECT_EQ(document.Effect().emitters.front().capacity, 16u);
    EXPECT_FALSE(document.IsDirty());
    ASSERT_TRUE(document.Commands().Redo());
    ASSERT_TRUE(document.Commands().Redo());
    EXPECT_EQ(document.Effect().emitters.size(), 2u);
    EXPECT_EQ(document.Effect().emitters.front().capacity, 32u);
}

TEST(ParticleEditorDocument, InvalidDraftDoesNotReplaceSourceOnSave)
{
    Storage          storage;
    ParticleDocument document(Uuid::Create(), storage.Bind());
    ASSERT_TRUE(document.Load()) << document.LastError();
    auto next                      = document.Effect();
    next.emitters.front().capacity = 0u;
    ASSERT_TRUE(document.Apply("Invalid capacity", std::move(next)));
    const auto before = storage.text;
    EXPECT_FALSE(document.Save());
    EXPECT_EQ(storage.writes, 0u);
    EXPECT_EQ(storage.text, before);
    EXPECT_TRUE(document.IsDirty());
    ASSERT_TRUE(document.Commands().Undo());
    EXPECT_FALSE(document.IsDirty());
    EXPECT_TRUE(document.Compiled().succeeded);
}

TEST(ParticleEditorDocument, NoOpPreservesHistoryAndRevision)
{
    Storage          storage;
    ParticleDocument document(Uuid::Create(), storage.Bind());
    ASSERT_TRUE(document.Load()) << document.LastError();
    const auto revision = document.Revision();
    ASSERT_TRUE(document.Apply("Unchanged", document.Effect()));
    EXPECT_EQ(document.Revision(), revision);
    EXPECT_FALSE(document.Commands().CanUndo());
    EXPECT_FALSE(document.IsDirty());
}
