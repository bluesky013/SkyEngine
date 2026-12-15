//
// Created on 2026/12/15.
//

#include <framework/interface/IModule.h>
#include <mcp/McpRegistry.h>
#include <mcp_editor/McpEditorProvider.h>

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
            return registered;
        }

        void Shutdown() override
        {
            if (registered) {
                if (auto *reg = McpRegistry::Get(); reg != nullptr) {
                    provider.Unregister(*reg);
                }
                registered = false;
            }
        }

    private:
        McpEditorProvider provider;
        bool              registered = false;
    };

} // namespace sky::mcp

REGISTER_MODULE_TAGGED(sky::mcp::McpEditorModule)
