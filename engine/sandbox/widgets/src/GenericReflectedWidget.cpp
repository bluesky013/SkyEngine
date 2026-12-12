//
// Created on 2026/10/04.
//

#include <editor/widgets/GenericReflectedWidget.h>

#include <editor/ui/UiDraw.h>

#include <editor/core/command/CommandService.h>
#include <editor/core/property/PropertyValidation.h>

#include <core/type/TypeInfo.h>

#include <ui/UIPaintContext.h>
#include <ui/text/UITextSystem.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

namespace sky::editor {

    namespace {

        namespace uc = uidraw;

        const serialize::TypeMemberNode *FloatMemberAt(const TypeNode *node, int ordinal)
        {
            if (node == nullptr) {
                return nullptr;
            }
            int idx = 0;
            for (const auto &entry : node->members) {
                const TypeInfoRT *info = entry.second.info;
                if (info == nullptr || info->staticInfo == nullptr || !info->staticInfo->isFloatingPoint) {
                    continue;
                }
                if (idx == ordinal) {
                    return &entry.second;
                }
                ++idx;
            }
            return nullptr;
        }

    } // namespace

    void GenericReflectedWidget::ResetInteraction(ReflectedWidgetHost &host, ReflectedInteractionReset mode)
    {
        (void)host;
        (void)mode;
        dragField     = nullptr;
        dragComponent = -1;
        dragValue     = 0.0;
    }

    sky::ui::UIRect GenericReflectedWidget::SliderRect(const sky::ui::UIRect &control) const
    {
        return sky::ui::UIRect{control.left, control.top, std::max(control.left, control.right - 60.0f - 6.0f), control.bottom};
    }

    sky::ui::UIRect GenericReflectedWidget::VectorCell(const UiMetrics &metrics, const sky::ui::UIRect &control, int index, int count) const
    {
        count             = std::max(count, 1);
        const float gap   = std::min(metrics.itemSpacing, std::max(0.0f, control.Width()) / static_cast<float>(count));
        const float width = std::max(0.0f, (control.Width() - gap * static_cast<float>(count - 1)) / static_cast<float>(count));
        const float left  = control.left + (width + gap) * static_cast<float>(index);
        return {left, control.top, left + width, control.bottom};
    }

    float GenericReflectedWidget::Fraction(float x, float left, float right) const
    {
        if (right <= left) {
            return 0.0f;
        }
        return std::clamp((x - left) / (right - left), 0.0f, 1.0f);
    }

    double GenericReflectedWidget::ReadComponent(const PropertyField &field, int index)
    {
        Any                              copy   = field.descriptor.GetValue();
        const serialize::TypeMemberNode *member = FloatMemberAt(field.descriptor.GetStructType(), index);
        if (copy.Data() == nullptr || member == nullptr) {
            return 0.0f;
        }
        PropertyDescriptor child(copy.Data(), member, std::string(), field.descriptor.GetCategory());
        const Any          value = child.GetValue();
        if (const float *f = value.GetAsConst<float>()) {
            return *f;
        }
        if (const double *d = value.GetAsConst<double>()) {
            return *d;
        }
        return 0.0f;
    }

    bool GenericReflectedWidget::WriteComponent(ReflectedWidgetHost &host, PropertyField &field, int index, const Any &value)
    {
        Any                              copy   = field.descriptor.GetValue();
        const serialize::TypeMemberNode *member = FloatMemberAt(field.descriptor.GetStructType(), index);
        if (copy.Data() == nullptr || member == nullptr) {
            return false;
        }
        PropertyDescriptor child(copy.Data(), member, std::string(), field.descriptor.GetCategory());
        if (!child.SetValue(value))
            return false;
        return host.Form().RequestEdit(field, Any(copy), host.Commands()) != CommandSubmission::REJECTED;
    }

    void GenericReflectedWidget::Paint(ReflectedWidgetHost &host, sky::ui::UIPaintContext &context, PropertyField &field, const sky::ui::UIRect &rect)
    {
        const UiTheme &th = host.Skin().Theme();

        if (field.kind == PropertyEditorKind::Bool) {
            const Any             value = field.descriptor.GetValue();
            const bool            on    = value.GetAsConst<bool>() != nullptr && *value.GetAsConst<bool>();
            const float           side  = th.metrics.checkboxSize;
            const float           cy    = (rect.top + rect.bottom) * 0.5f;
            const sky::ui::UIRect box{rect.left, cy - side * 0.5f, rect.left + side, cy + side * 0.5f};
            host.Skin().DrawCheckbox(context, box, on, host.IsHovered(field));
            uc::Text(context, on ? "true" : "false", th.fonts.value, sky::ui::UIRect{box.right + 8.0f, rect.top, rect.right, rect.bottom},
                     field.control.readOnly ? th.colors.textDisabled : th.colors.textMuted, host.Text());
            return;
        }

        if (field.kind == PropertyEditorKind::Vector) {
            const int          count     = std::max(1, static_cast<int>(field.control.componentCount));
            static const char *labels[4] = {"X", "Y", "Z", "W"};
            for (int i = 0; i < count && i < 4; ++i) {
                const sky::ui::UIRect cell = VectorCell(th.metrics, rect, i, count);
                host.Skin().DrawField(context, cell, false, false);
                const float labelLeft  = std::min(cell.right, cell.left + th.metrics.controlPad);
                const float labelRight = std::min(cell.right, labelLeft + uc::TextWidth(labels[i], th.fonts.tiny, host.Text()));
                uc::Text(context, labels[i], th.fonts.tiny, {labelLeft, cell.top, labelRight, cell.bottom}, th.colors.textMuted, host.Text(),
                         uc::HAlign::Left, uc::VAlign::Middle, false);
                char buffer[32] = {0};
                std::snprintf(buffer, sizeof(buffer), "%.6g", ReadComponent(field, i));
                const float valueLeft = std::min(cell.right, labelRight + th.metrics.controlPad);
                uc::Text(context, buffer, th.fonts.small,
                         sky::ui::UIRect{valueLeft, cell.top, std::max(valueLeft, cell.right - th.metrics.controlPad), cell.bottom}, th.colors.text,
                         host.Text());
            }
            return;
        }

        if (field.control.HasSliderRange() && field.kind != PropertyEditorKind::String) {
            const sky::ui::UIRect slider = SliderRect(rect);
            double                v      = 0.0;
            const Any             value  = field.descriptor.GetValue();
            if (const float *f = value.GetAsConst<float>()) {
                v = *f;
            } else if (const double *d = value.GetAsConst<double>()) {
                v = *d;
            } else if (const int32_t *i = value.GetAsConst<int32_t>()) {
                v = *i;
            } else if (const uint32_t *u = value.GetAsConst<uint32_t>()) {
                v = *u;
            }
            if (dragField == &field) {
                v = dragValue;
            }
            host.Skin().DrawSlider(context, slider, static_cast<float>(v), static_cast<float>(field.control.rangeMin),
                                   static_cast<float>(field.control.rangeMax));
            const sky::ui::UIRect valueBox{slider.right + 6.0f, rect.top, rect.right, rect.bottom};
            char                  buffer[32] = {0};
            if (field.kind == PropertyEditorKind::Integer) {
                std::snprintf(buffer, sizeof(buffer), "%.0f", std::trunc(v));
            } else {
                std::snprintf(buffer, sizeof(buffer), "%.6g", v);
            }
            host.Skin().DrawField(context, valueBox, false, false);
            uc::Text(context, buffer, th.fonts.value, valueBox, th.colors.text, host.Text(), uc::HAlign::Center);
            return;
        }

        host.Skin().DrawField(context, rect, false, false);
        const float    textRight = (field.kind == PropertyEditorKind::Enum) ? rect.right - 18.0f : rect.right - 5.0f;
        const uint32_t textColor = field.control.readOnly ? th.colors.textDisabled : th.colors.text;
        uc::Text(context, FormatPropertyValue(field.descriptor, field.control), th.fonts.value,
                 sky::ui::UIRect{rect.left + 6.0f, rect.top, textRight, rect.bottom}, textColor, host.Text());
        if (field.kind == PropertyEditorKind::Enum && !field.control.enumNames.empty()) {
            host.Skin().DrawTriangle(context, rect.right - 13.0f, (rect.top + rect.bottom) * 0.5f, true, th.colors.textMuted);
        }
    }

    void GenericReflectedWidget::BeginScalarTextEdit(ReflectedWidgetHost &host, PropertyField &field)
    {
        std::string initial    = FormatPropertyValue(field.descriptor, field.control);
        const Any   current    = field.descriptor.GetValue();
        char        buffer[64] = {0};
        if (const float *value = current.GetAsConst<float>()) {
            std::snprintf(buffer, sizeof(buffer), "%.*g", std::numeric_limits<float>::max_digits10, static_cast<double>(*value));
            initial = buffer;
        } else if (const double *value = current.GetAsConst<double>()) {
            std::snprintf(buffer, sizeof(buffer), "%.*g", std::numeric_limits<double>::max_digits10, *value);
            initial = buffer;
        }
        ReflectedWidgetHost     *h         = &host;
        PropertyField           *t         = &field;
        const PropertyEditorKind inputKind = (field.kind == PropertyEditorKind::String) ? PropertyEditorKind::String : field.kind;
        host.BeginTextEdit(field, -1, inputKind, initial, [h, t](const std::string &text) {
            bool ok    = false;
            Any  value = ParseValueText(t->descriptor.GetType(), t->control, text, ok);
            if (!ok) {
                return false;
            }
            const Any         previous = t->descriptor.GetValue();
            const TypeInfoRT *info     = value.Info();
            if (info && info->staticInfo && info->staticInfo->isArithmetic && previous && previous.Info() &&
                previous.Info()->registeredId == info->registeredId && std::memcmp(previous.Data(), value.Data(), info->staticInfo->size) == 0) {
                return true;
            }
            if (h->Form().RequestEdit(*t, std::move(value), h->Commands()) == CommandSubmission::REJECTED)
                return false;
            h->RefreshForm();
            return true;
        });
    }

    bool
    GenericReflectedWidget::OnDown(ReflectedWidgetHost &host, PropertyField &field, const sky::ui::UIPointerEvent &event, const sky::ui::UIRect &rect)
    {
        if (field.control.readOnly || !field.descriptor.CanEdit()) {
            return false;
        }
        switch (field.kind) {
        case PropertyEditorKind::Bool: {
            const Any  value = field.descriptor.GetValue();
            const bool on    = value.GetAsConst<bool>() != nullptr && *value.GetAsConst<bool>();
            host.Form().RequestEdit(field, Any(!on), host.Commands());
            host.RefreshForm();
            return true;
        }
        case PropertyEditorKind::Vector: {
            const int count = std::max(1, static_cast<int>(field.control.componentCount));
            for (int i = 0; i < count; ++i) {
                if (VectorCell(host.Skin().Theme().metrics, rect, i, count).Contains(event.x, event.y)) {
                    const auto *member = FloatMemberAt(field.descriptor.GetStructType(), i);
                    if (!member) {
                        return false;
                    }
                    const auto          *type        = member->info;
                    ReflectedWidgetHost *h           = &host;
                    PropertyField       *t           = &field;
                    const int            component   = i;
                    char                 initial[64] = {0};
                    const int            precision = type->registeredId == TypeInfo<float>::RegisteredId() ? std::numeric_limits<float>::max_digits10
                                                                                                           : std::numeric_limits<double>::max_digits10;
                    std::snprintf(initial, sizeof(initial), "%.*g", precision, ReadComponent(field, i));
                    host.BeginTextEdit(field, component, PropertyEditorKind::Float, initial, [this, h, t, component, type](const std::string &text) {
                        bool        ok     = false;
                        Any         parsed = ParseValueText(TypeInfoObj<double>::Get()->RtInfo(), {}, text, ok);
                        const auto *value  = parsed.GetAsConst<double>();
                        if (!ok || !value || !std::isfinite(*value)) {
                            return false;
                        }
                        if (type->registeredId == TypeInfo<float>::RegisteredId()) {
                            const float rounded = std::strtof(text.c_str(), nullptr);
                            if (!std::isfinite(rounded)) {
                                return false;
                            }
                            parsed = Any(rounded);
                        } else if (type->registeredId != TypeInfo<double>::RegisteredId()) {
                            return false;
                        }
                        if (!WriteComponent(*h, *t, component, parsed)) {
                            return false;
                        }
                        h->RefreshForm();
                        return true;
                    });
                    return true;
                }
            }
            return false;
        }
        default:
            if (field.control.HasSliderRange() && field.kind != PropertyEditorKind::String) {
                const sky::ui::UIRect slider = SliderRect(rect);
                const sky::ui::UIRect valueBox{slider.right + 6.0f, rect.top, rect.right, rect.bottom};
                if (valueBox.Contains(event.x, event.y)) {
                    BeginScalarTextEdit(host, field);
                    return true;
                }
                dragField     = &field;
                dragControl   = rect;
                dragComponent = -1;
                dragValue = field.control.rangeMin + Fraction(event.x, slider.left, slider.right) * (field.control.rangeMax - field.control.rangeMin);
                if (field.control.rangeStep > 0.0) {
                    const double step = field.control.rangeStep;
                    dragValue         = field.control.rangeMin + std::round((dragValue - field.control.rangeMin) / step) * step;
                }
                host.MarkDirty();
                return true;
            }
            BeginScalarTextEdit(host, field);
            return true;
        }
    }

    bool GenericReflectedWidget::OnMove(ReflectedWidgetHost &host, const sky::ui::UIPointerEvent &event)
    {
        if (dragField == nullptr || dragComponent >= 0) {
            return false;
        }
        const sky::ui::UIRect slider = SliderRect(dragControl);
        const float           t      = Fraction(event.x, slider.left, slider.right);
        dragValue                    = dragField->control.rangeMin + t * (dragField->control.rangeMax - dragField->control.rangeMin);
        if (dragField->control.rangeStep > 0.0) {
            const double step = dragField->control.rangeStep;
            dragValue         = dragField->control.rangeMin + std::round((dragValue - dragField->control.rangeMin) / step) * step;
        }
        host.MarkDirty();
        return true;
    }

    bool GenericReflectedWidget::OnUp(ReflectedWidgetHost &host, const sky::ui::UIPointerEvent &event)
    {
        (void)event;
        if (dragField == nullptr || dragComponent >= 0) {
            return false;
        }
        PropertyField &field = *dragField;
        const double   value = dragValue;
        dragField            = nullptr;
        host.Form().RequestEdit(field, ConstrainValue(field.descriptor.GetType(), field.control, Any(value)), host.Commands());
        host.RefreshForm();
        return true;
    }

} // namespace sky::editor
