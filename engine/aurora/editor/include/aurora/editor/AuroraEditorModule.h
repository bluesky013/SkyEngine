//
// Stages the editor extension; persistent and runtime metadata have separate module owners.
//

#pragma once

#include <editor/core/extension/EditorExtensionRegistry.h>
#include <framework/interface/IModule.h>

#include <memory>

namespace sky::aurora::editor {

    class AuroraEditorModule : public sky::IModule {
    public:
        AuroraEditorModule();
        ~AuroraEditorModule() override;

        void RegisterMeta() override;
        bool Init(const sky::StartArguments &args) override;
        void Shutdown() override;

    private:
        struct Impl;
        std::unique_ptr<Impl>              impl;
        sky::editor::ScopedEditorExtension stagedExtension;
    };

} // namespace sky::aurora::editor
