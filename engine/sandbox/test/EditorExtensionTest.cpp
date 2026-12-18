//
// Created on 2026/09/21.
//

#include <editor/core/actor/EditorActorCreation.h>
#include <editor/core/asset/AssetCreator.h>
#include <editor/core/extension/DefaultEditorExtension.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/extension/EditorExtensionHost.h>
#include <editor/core/extension/EditorExtensionRegistry.h>
#include <editor/core/extension/EditorScopeStack.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::editor;

namespace {

    class DummyAssetCreator : public AssetCreatorBase {
    public:
        std::string GetExtension() const override
        {
            return "dummy";
        }
        void CreateAsset(const FilePath &) override
        {
        }
    };

    class DummyExtension : public EditorExtension {
    public:
        const char *GetName() const override
        {
            return "DummyExtension";
        }

        void Register() override
        {
            AssetCreatorManager::Get()->RegisterTool(Name("dummy"), new DummyAssetCreator());
            EXPECT_TRUE(EditorActorCreation::Get()->RegisterCreation({"dummy", "DummyActor", "Test", 0, [](Actor &) { return true; }}));
        }

        void Unregister() override
        {
            AssetCreatorManager::Get()->UnRegisterTool(Name("dummy"));
            EXPECT_TRUE(EditorActorCreation::Get()->UnRegisterCreation("dummy"));
        }
    };

} // namespace

TEST(EditorExtensionTest, RegisterAndUnregister)
{
    EditorExtensionHost host;
    host.Add(std::make_unique<DummyExtension>());
    EXPECT_EQ(host.GetCount(), 1u);
    EXPECT_NE(host.Find("DummyExtension"), nullptr);
    EXPECT_FALSE(host.IsRegistered());

    host.RegisterAll();
    EXPECT_TRUE(host.IsRegistered());
    EXPECT_NE(AssetCreatorManager::Get()->GetTools().find(Name("dummy")), AssetCreatorManager::Get()->GetTools().end());
    EXPECT_FALSE(EditorActorCreation::Get()->GetTools().empty());

    host.UnregisterAll();
    EXPECT_FALSE(host.IsRegistered());
    EXPECT_EQ(AssetCreatorManager::Get()->GetTools().count(Name("dummy")), 0u);
    EXPECT_TRUE(EditorActorCreation::Get()->GetTools().empty());
}

TEST(EditorExtensionTest, IconDirectoriesAreExposed)
{
    // An extension with no override contributes no icon roots.
    DummyExtension dummy;
    EXPECT_TRUE(dummy.GetIconDirectories().empty());

    class IconExtension : public EditorExtension {
    public:
        const char *GetName() const override
        {
            return "IconExtension";
        }
        void Register() override
        {
        }
        void Unregister() override
        {
        }

        std::vector<std::string> GetIconDirectories() const override
        {
            return {"icons/aurora"};
        }
    };

    EditorExtensionHost host;
    host.Add(std::make_unique<IconExtension>());
    ASSERT_EQ(host.GetExtensions().size(), 1u);
    const std::vector<std::string> dirs = host.GetExtensions().front()->GetIconDirectories();
    ASSERT_EQ(dirs.size(), 1u);
    EXPECT_EQ(dirs.front(), "icons/aurora");
}

TEST(EditorExtensionTest, DefaultExtensionDeclaresBuiltinIconRoot)
{
    PanelRegistry                  registry;
    DefaultEditorExtension         extension(registry);
    const std::vector<std::string> dirs = extension.GetIconDirectories();
    ASSERT_EQ(dirs.size(), 1u);
    EXPECT_EQ(dirs.front(), "icons");
}

TEST(EditorExtensionTest, ExtensionActionsGoThroughRegistry)
{
    // An extension contributes actions from Register() and removes them from Unregister();
    // the host drains extensions before the host's built-in actions are registered, so they
    // survive (see SandboxModule::BuildEditor).
    class ActionExtension : public EditorExtension {
    public:
        const char *GetName() const override
        {
            return "ActionExtension";
        }
        void Register() override
        {
            EditorActionRegistry::Get()->Add({.id = "ext.demo", .label = "Demo", .invoke = []() {}});
        }
        void Unregister() override
        {
            EditorActionRegistry::Get()->Remove(EditorScopeStack::GlobalScope(), "ext.demo");
        }
    };

    EditorActionRegistry::Get()->Clear();
    EditorScopeStack::Get()->Clear();

    EditorExtensionHost host;
    host.Add(std::make_unique<ActionExtension>());
    host.RegisterAll();
    EXPECT_NE(EditorActionRegistry::Get()->Find("ext.demo"), nullptr);

    host.UnregisterAll();
    EXPECT_EQ(EditorActionRegistry::Get()->Find("ext.demo"), nullptr);

    EditorActionRegistry::Get()->Clear();
    EditorScopeStack::Get()->Clear();
}

namespace {
    class EditCounterCommand final : public UndoCommand {
    public:
        explicit EditCounterCommand(int &value) : value(value)
        {
        }
        void Do() override
        {
            ++value;
        }
        void Undo() override
        {
            --value;
        }

    private:
        int &value;
    };
    class EditExtension final : public EditorExtension {
    public:
        EditExtension(EditorEditState state, int &value, bool valid = true) : state(state), value(value), valid(valid)
        {
        }
        const char *GetName() const override
        {
            return "EditExtension";
        }
        void Register() override
        {
        }
        void Unregister() override
        {
        }
        EditorEditResult MakePropertyEdit(Actor &, const PropertyDescriptor &, const Any &) override
        {
            return Prepare();
        }
        EditorEditResult PrepareComponentAddition(Actor &, ComponentBase &) override
        {
            return Prepare();
        }

    private:
        EditorEditResult Prepare()
        {
            if (state == EditorEditState::Ready)
                return {state, valid ? std::make_unique<EditCounterCommand>(value) : nullptr, {}};
            return {state, {}, state == EditorEditState::Error ? "rejected by domain" : ""};
        }
        EditorEditState state;
        int            &value;
        bool            valid;
    };
} // namespace

TEST(EditorExtensionTest, DomainEditsAreOwnedCommandsAndUnregisteredHostsDoNotHandle)
{
    Actor               actor(Uuid::Create());
    TransformComponent  component;
    PropertyDescriptor  property;
    int                 value = 0;
    EditorExtensionHost host;
    host.Add(std::make_unique<EditExtension>(EditorEditState::Ready, value));
    EXPECT_EQ(host.MakePropertyEdit(actor, property, Any{}).state, EditorEditState::Unhandled);
    host.RegisterAll();
    auto result = host.MakePropertyEdit(actor, property, Any{});
    ASSERT_EQ(result.state, EditorEditState::Ready);
    EXPECT_EQ(value, 0);
    EXPECT_EQ(host.PrepareComponentAddition(actor, component).state, EditorEditState::Ready);
    host.UnregisterAll();
    EXPECT_EQ(host.MakePropertyEdit(actor, property, Any{}).state, EditorEditState::Unhandled);
    EXPECT_EQ(host.PrepareComponentAddition(actor, component).state, EditorEditState::Unhandled);
    ASSERT_TRUE(result.command->TryDo());
    EXPECT_EQ(value, 1);
    ASSERT_TRUE(result.command->TryUndo());
    EXPECT_EQ(value, 0);
}

TEST(EditorExtensionTest, ConflictingFailedAndInvalidPreparedEditsNeverExecute)
{
    Actor              actor(Uuid::Create());
    TransformComponent component;
    PropertyDescriptor property;
    int                value = 0;
    for (int mode = 0; mode < 3; ++mode) {
        EditorExtensionHost host;
        if (mode != 2)
            host.Add(std::make_unique<EditExtension>(EditorEditState::Ready, value));
        host.Add(std::make_unique<EditExtension>(mode == 1 ? EditorEditState::Error : EditorEditState::Ready, value, mode != 2));
        host.RegisterAll();
        auto propertyResult  = host.MakePropertyEdit(actor, property, Any{});
        auto componentResult = host.PrepareComponentAddition(actor, component);
        EXPECT_EQ(propertyResult.state, EditorEditState::Error);
        EXPECT_EQ(componentResult.state, EditorEditState::Error);
        EXPECT_FALSE(propertyResult.command);
        EXPECT_FALSE(componentResult.command);
        EXPECT_FALSE(propertyResult.error.empty());
        EXPECT_FALSE(componentResult.error.empty());
        EXPECT_EQ(value, 0);
    }
}

TEST(EditorExtensionTest, RegistryScopesStagedExtensionsAndTransfersOwnership)
{
    struct StubExtension final : EditorExtension {
        explicit StubExtension(const char *name) : name(name)
        {
        }
        const char *GetName() const override
        {
            return name;
        }
        void Register() override
        {
        }
        void Unregister() override
        {
        }
        const char *name;
    };

    auto *registry = EditorExtensionRegistry::Get();
    registry->TakeAll();
    EXPECT_FALSE(registry->Add(nullptr));

    {
        auto handle = registry->Add(std::make_unique<StubExtension>("scoped"));
        ASSERT_TRUE(handle);
        handle.Reset();
        EXPECT_TRUE(registry->TakeAll().empty());
    }

    {
        auto handle = registry->Add(std::make_unique<StubExtension>("taken"));
        ASSERT_TRUE(handle);
        auto taken = registry->TakeAll();
        ASSERT_EQ(taken.size(), 1u);
        EXPECT_STREQ(taken.front()->GetName(), "taken");
    }
    EXPECT_TRUE(registry->TakeAll().empty());

    auto movedFrom = registry->Add(std::make_unique<StubExtension>("moved"));
    ASSERT_TRUE(movedFrom);
    auto movedTo = std::move(movedFrom);
    EXPECT_FALSE(movedFrom);
    movedTo.Reset();
    EXPECT_TRUE(registry->TakeAll().empty());

    auto stale = registry->Add(std::make_unique<StubExtension>("stale"));
    ASSERT_TRUE(stale);
    registry->TakeAll();
    stale.Reset();
    EXPECT_TRUE(registry->TakeAll().empty());
}
