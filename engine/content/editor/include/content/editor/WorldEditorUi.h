#pragma once

#include <memory>

namespace sky::editor {
    class IWorldEditorUi;
    std::unique_ptr<IWorldEditorUi> CreateWorldEditorUi();
} // namespace sky::editor
