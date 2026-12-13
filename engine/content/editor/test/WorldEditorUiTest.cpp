#include <algorithm>
#include <content/editor/WorldDocument.h>
#include <content/editor/WorldEditorUi.h>
#include <editor/core/EditorCore.h>
#include <editor/ui/UiTheme.h>
#include <editor/widgets/IWorldEditorUi.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>

namespace sky::editor {
    namespace {
        class WorldEditorUiTest : public testing::Test {
        protected:
            void SetUp() override
            {
                EditorCore::GetCommandService().Clear();
                WorldSubSystemRegistration registration;
                registration.factory = [](World &, const Any &) { return std::make_unique<IWorldSubSystem>(); };
                ASSERT_TRUE(WorldSubSystemRegistry::Get().Register(Name("ContentEditorUiTest"), std::move(registration)));
            }
            void TearDown() override
            {
                EditorCore::GetCommandService().Clear();
                WorldSubSystemRegistry::Get().Unregister(Name("ContentEditorUiTest"));
            }
            static void ToggleFirst(sky::ui::UIElement &panel)
            {
                const auto &metrics = GetDefaultUiTheme().metrics;
                const auto  names   = WorldSubSystemRegistry::Get().GetNames();
                panel.Arrange(
                    {0.f, 0.f, metrics.listColumnWidth * 3.f, metrics.panelHeaderHeight + metrics.rowHeight * static_cast<float>(names.size() + 1)});
                panel.SynchronizeLayout();
                sky::ui::UIPointerEvent event;
                event.action   = sky::ui::UIPointerAction::DOWN;
                event.x        = metrics.controlPad * 0.5f + metrics.checkboxPad + metrics.checkboxSize * 0.5f;
                const auto row = std::find(names.begin(), names.end(), Name("ContentEditorUiTest"));
                ASSERT_NE(row, names.end());
                event.y = metrics.panelHeaderHeight + static_cast<float>(row - names.begin()) * metrics.rowHeight +
                          (metrics.rowHeight - metrics.checkboxPad) * 0.5f;
                EXPECT_EQ(panel.OnPointerEvent(event), sky::ui::UIEventResult::HANDLED);
            }
        };
    } // namespace

    TEST_F(WorldEditorUiTest, OnlyOwningProviderCanReplaceDocument)
    {
        WorldDocument first("", WorldDocument::Access::LEGACY_EDITABLE), second("", WorldDocument::Access::LEGACY_EDITABLE);
        auto          owner    = CreateWorldEditorUi();
        auto          stranger = CreateWorldEditorUi();
        auto          panel    = owner->CreateConfigPanel(nullptr, "Config", &first);
        stranger->BindDocument(panel.get(), &second, true);
        ToggleFirst(*panel);
        bool enabled = false;
        EXPECT_TRUE(first.IsSubSystemEnabled("ContentEditorUiTest", enabled));
        EXPECT_TRUE(enabled);
        EXPECT_FALSE(second.IsSubSystemEnabled("ContentEditorUiTest", enabled));

        owner->BindDocument(panel.get(), &second, false);
        ToggleFirst(*panel);
        EXPECT_TRUE(second.IsSubSystemEnabled("ContentEditorUiTest", enabled));
        EXPECT_TRUE(enabled);
    }

    TEST_F(WorldEditorUiTest, RetainedPanelCanBeReleasedAfterProvider)
    {
        WorldDocument document("", WorldDocument::Access::LEGACY_EDITABLE);
        auto          provider = CreateWorldEditorUi();
        auto          panel    = provider->CreateConfigPanel(nullptr, "Config", &document);
        provider.reset();
        ToggleFirst(*panel);
        bool enabled = false;
        EXPECT_TRUE(document.IsSubSystemEnabled("ContentEditorUiTest", enabled));
        EXPECT_TRUE(enabled);
        panel.reset();
    }
} // namespace sky::editor
