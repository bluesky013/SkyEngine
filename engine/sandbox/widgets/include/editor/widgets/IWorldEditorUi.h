#pragma once

#include <editor/widgets/ModalDialog.h>

#include <memory>
#include <string>

namespace sky::ui {
    class UITextSystem;
}

namespace sky::editor {
    class IWorldDocument;

    class INewWorldDialog : public ModalDialog {
    public:
        virtual void SetOnCreate(std::function<void(const std::string &)> handler) = 0;
        virtual void Open(const std::string &location, const std::string &name)    = 0;
    };

    class IWorldEditorUi {
    public:
        virtual ~IWorldEditorUi() = default;
        virtual std::unique_ptr<sky::ui::UIElement>
        CreateConfigPanel(sky::ui::UITextSystem *text, const std::string &title, IWorldDocument *document) = 0;
        virtual std::unique_ptr<INewWorldDialog> CreateNewWorldDialog(sky::ui::UITextSystem *text)         = 0;
        // Only panels created by this provider are accepted; unknown elements are unchanged.
        virtual void BindDocument(sky::ui::UIElement *element, IWorldDocument *document, bool refresh) = 0;
    };
} // namespace sky::editor
