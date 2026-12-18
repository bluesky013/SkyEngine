#pragma once

#include <editor/core/property/ReflectedForm.h>
#include <ui/UIElement.h>

#include <functional>
#include <memory>
#include <string>

namespace sky::ui {
    class UITextSystem;
} // namespace sky::ui

namespace sky::editor {

    class CommandService;
    class ReflectedFormView;

    // Owns a panel-hosted ReflectedFormView handle and detaches it before sibling panel state tears down.
    class ReflectedFormSlot {
    public:
        ReflectedFormSlot() = default;
        ~ReflectedFormSlot();
        ReflectedFormSlot(const ReflectedFormSlot &)            = delete;
        ReflectedFormSlot &operator=(const ReflectedFormSlot &) = delete;

        std::unique_ptr<sky::ui::UIElement> CreateView(sky::ui::UITextSystem *text,
                                                       std::string            title,
                                                       CommandService        &commands,
                                                       const PropertyObject  &object,
                                                       std::function<void()>  onEdited,
                                                       sky::ui::UISize        fallbackSize = {300.f, 240.f});

        ReflectedFormView *ActiveForm() const noexcept;
        bool               HasActiveInteraction() const noexcept;
        void               Refresh();
        void               Detach();

    private:
        class Host;
        struct Binding;
        std::shared_ptr<Binding> binding;
    };

} // namespace sky::editor
