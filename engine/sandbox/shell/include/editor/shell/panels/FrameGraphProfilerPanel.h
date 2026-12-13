//
// Created on 2026/12/13.
//

#pragma once

#include <editor/core/profiler/FrameProfilerModel.h>
#include <editor/ui/PanelChrome.h>
#include <ui/UIElement.h>
#include <ui/UIRect.h>

#include <string>

namespace sky::ui {
    class UIPaintContext;
    class UITextSystem;
} // namespace sky::ui

namespace sky::editor {

    struct UiTheme;

    class FrameGraphProfilerPanel final : public sky::ui::UIElement, public IPanelChrome {
    public:
        FrameGraphProfilerPanel(FrameProfilerModel *model, sky::ui::UITextSystem *text, std::string title = "FrameGraph Profiler");
        ~FrameGraphProfilerPanel() override = default;

        const char *GetTypeName() const override
        {
            return "FrameGraphProfilerPanel";
        }
        void SetTitleBarVisible(bool visible) override;
        void SetModel(FrameProfilerModel *inModel);

        void              OnPaint(sky::ui::UIPaintContext &context) override;
        sky::ui::UIEventResult OnPointerEvent(const sky::ui::UIPointerEvent &event) override;

        sky::ui::UIRect GetGpuToggleRect() const;
        sky::ui::UIRect GetAliasingToggleRect() const;

    private:
        void ComputeControlRects(const sky::ui::UIRect &content, const UiTheme &theme,
                                 sky::ui::UIRect &gpuRect, sky::ui::UIRect &aliasRect) const;

        FrameProfilerModel    *model        = nullptr;
        sky::ui::UITextSystem *textSystem   = nullptr;
        std::string            title;
        bool                   titleVisible = true;
        bool                   hoverGpu     = false;
        bool                   hoverAlias   = false;
        float                  scrollOffset = 0.0f;
        float                  lastContentHeight = 0.0f;
    };

} // namespace sky::editor
