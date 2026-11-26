#pragma once

#include <editor/core/extension/EditorExtension.h>

#include <string>
#include <vector>

namespace sky::content::editor {

    class ContentEditorExtension : public sky::editor::EditorExtension {
    public:
        const char *GetName() const override;
        void        Register() override;
        void        Unregister() override;

        std::vector<std::string> GetIconDirectories() const override;
    };

} // namespace sky::content::editor
