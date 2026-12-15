//
// Created on 2026/12/15.
//

#include <editor/core/extension/EditorHostServices.h>
#include <framework/interface/IModule.h>
#include <mcp/McpRegistry.h>
#include <mcp_editor/McpEditorProvider.h>

#include <cstdint>

namespace sky::mcp {

    class McpEditorModule final : public IModule {
    public:
        McpEditorModule()           = default;
        ~McpEditorModule() override = default;

        bool Init(const StartArguments &) override
        {
            auto *reg = McpRegistry::Get();
            if (reg == nullptr) {
                return false;
            }
            registered = provider.Register(*reg);
            if (!registered) {
                return false;
            }

            if (auto *hostReg = editor::EditorHostServiceRegistry::Get(); hostReg != nullptr) {
                projectListenerId = hostReg->AddProjectRootListener([](std::string_view root) {
                    if (auto *r = McpRegistry::Get(); r != nullptr) {
                        r->NotifyProjectRootChanged(root);
                    }
                });
                const std::string existingRoot = hostReg->GetProjectRoot();
                if (!existingRoot.empty()) {
                    reg->NotifyProjectRootChanged(existingRoot);
                }
            }
            return true;
        }

        void Shutdown() override
        {
            if (projectListenerId != 0) {
                if (auto *hostReg = editor::EditorHostServiceRegistry::Get(); hostReg != nullptr) {
                    hostReg->RemoveProjectRootListener(projectListenerId);
                }
                projectListenerId = 0;
            }
            if (registered) {
                if (auto *reg = McpRegistry::Get(); reg != nullptr) {
                    provider.Unregister(*reg);
                }
                registered = false;
            }
        }

    private:
        McpEditorProvider provider;
        bool              registered        = false;
        uint64_t          projectListenerId = 0;
    };

} // namespace sky::mcp

REGISTER_MODULE_TAGGED(sky::mcp::McpEditorModule)
