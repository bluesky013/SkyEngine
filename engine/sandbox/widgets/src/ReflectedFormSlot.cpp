#include <editor/widgets/ReflectedFormSlot.h>

#include <editor/core/EditorCore.h>
#include <editor/ui/UiTheme.h>
#include <editor/widgets/ReflectedFormView.h>
#include <ui/UIPaintContext.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace sky::editor {

    struct ReflectedFormSlot::Binding {
        ReflectedFormSlot::Host *view = nullptr;
        ReflectedFormView       *form = nullptr;
    };

    class ReflectedFormSlot::Host final : public sky::ui::UIElement {
    public:
        Host(sky::ui::UITextSystem                      *text,
             std::string                                 title,
             CommandService                             &commands,
             const PropertyObject                       &object,
             std::shared_ptr<ReflectedFormSlot::Binding> binding,
             std::function<void()>                       onEdited,
             sky::ui::UISize                             fallbackSize)
            : binding(std::move(binding)), fallbackSize(fallbackSize)
        {
            auto child = std::make_unique<ReflectedFormView>(
                text, std::move(title),
                ReflectedFormContext{commands, EditorCore::GetPropertyEditors(), EditorCore::GetPropertyChanges(), GetDefaultUiTheme()});
            form = child.get();
            if (this->binding) {
                this->binding->view = this;
                this->binding->form = form;
            }
            form->Bind(object);
            form->SetOnEdited(std::move(onEdited));
            AddChild(std::move(child));
        }

        ~Host() override
        {
            if (binding && binding->view == this) {
                binding->view = nullptr;
                binding->form = nullptr;
            }
        }

        void Detach()
        {
            if (binding && binding->view == this) {
                binding->view = nullptr;
                binding->form = nullptr;
            }
            form = nullptr;
            ClearChildren();
        }

        void OnPaint(sky::ui::UIPaintContext &context) override
        {
            context.AddRect(GetBounds(), GetDefaultUiTheme().colors.panel);
        }

        void SynchronizeLayout() override
        {
            if (form)
                form->SynchronizeLayout();
        }

        void ArrangeChildren(const sky::ui::UIRect &content) override
        {
            if (!form)
                return;
            const float pad    = GetDefaultUiTheme().metrics.controlPad;
            const float left   = std::min(content.left + pad, content.right);
            const float top    = std::min(content.top + pad, content.bottom);
            const float right  = std::max(left, content.right - pad);
            const float bottom = std::max(top, content.bottom - pad);
            form->Arrange({left, top, right, bottom});
        }

        bool WantsPointerCapture() const override
        {
            return form && form->WantsPointerCapture();
        }

    protected:
        sky::ui::UISize OnMeasure(const sky::ui::UIConstraints &constraints) override
            {
                sky::ui::UISize size = constraints.maxSize;
                if (!std::isfinite(size.width))
                    size.width = fallbackSize.width;
                if (!std::isfinite(size.height))
                    size.height = fallbackSize.height;
                return size;
            }

    private:
        std::shared_ptr<ReflectedFormSlot::Binding> binding;
        ReflectedFormView                          *form = nullptr;
        sky::ui::UISize                             fallbackSize{300.f, 240.f};
    };

    ReflectedFormSlot::~ReflectedFormSlot()
    {
        Detach();
    }

    std::unique_ptr<sky::ui::UIElement> ReflectedFormSlot::CreateView(sky::ui::UITextSystem *text,
                                                                      std::string            title,
                                                                      CommandService        &commands,
                                                                      const PropertyObject  &object,
                                                                      std::function<void()>  onEdited,
                                                                      sky::ui::UISize        fallbackSize)
    {
        Detach();
        binding = std::make_shared<Binding>();
        return std::make_unique<Host>(text, std::move(title), commands, object, binding, std::move(onEdited), fallbackSize);
    }

    ReflectedFormView *ReflectedFormSlot::ActiveForm() const noexcept
    {
        return binding ? binding->form : nullptr;
    }

    bool ReflectedFormSlot::HasActiveInteraction() const noexcept
    {
        auto *form = ActiveForm();
        return form && form->HasActiveInteraction();
    }

    void ReflectedFormSlot::Refresh()
    {
        if (auto *form = ActiveForm())
            form->Refresh();
    }

    void ReflectedFormSlot::Detach()
    {
        if (binding && binding->view)
            binding->view->Detach();
        binding.reset();
    }

} // namespace sky::editor
