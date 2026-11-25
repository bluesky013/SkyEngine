//
// Created on 2026/10/04.
//

#pragma once

#include <editor/widgets/ReflectedWidget.h>

#include <vector>

namespace sky::editor {

    // Default widget for generic scalar, enum and floating-point vector fields.
    // Specialized Color/Rotation/Asset widgets take precedence.
    class GenericReflectedWidget : public ReflectedWidget {
    public:
        PropertyEditorKind Kind() const override
        {
            return PropertyEditorKind::Unknown;
        }
        void ResetInteraction(ReflectedWidgetHost &host, ReflectedInteractionReset mode) override;
        bool IsInteracting() const override
        {
            return dragField != nullptr;
        }

        void Paint(ReflectedWidgetHost &host, sky::ui::UIPaintContext &context, PropertyField &field, const sky::ui::UIRect &rect) override;
        bool OnDown(ReflectedWidgetHost &host, PropertyField &field, const sky::ui::UIPointerEvent &event, const sky::ui::UIRect &rect) override;
        bool OnMove(ReflectedWidgetHost &host, const sky::ui::UIPointerEvent &event) override;
        bool OnUp(ReflectedWidgetHost &host, const sky::ui::UIPointerEvent &event) override;

    private:
        sky::ui::UIRect SliderRect(const sky::ui::UIRect &control) const;
        sky::ui::UIRect VectorCell(const UiMetrics &metrics, const sky::ui::UIRect &control, int index, int count) const;
        float           Fraction(float x, float left, float right) const;
        static double   ReadComponent(const PropertyField &field, int index);
        bool            WriteComponent(ReflectedWidgetHost &host, PropertyField &field, int index, const Any &value);
        void            BeginScalarTextEdit(ReflectedWidgetHost &host, PropertyField &field);

        PropertyField  *dragField = nullptr;
        sky::ui::UIRect dragControl;
        int             dragComponent = -1;
        double          dragValue     = 0.0;
    };

} // namespace sky::editor
