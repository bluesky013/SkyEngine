//
// Aurora-owned MCP tool provider for procedural .skymesh authoring, typed .mat/.mati
// inspection & instance creation, and 3D model import. Registered by AuroraEditorModule.
//

#pragma once

#include <mcp/IMcpProvider.h>

#include <string_view>

namespace sky::aurora::editor {

    class AuroraMcpProvider final : public sky::mcp::IMcpProvider {
    public:
        AuroraMcpProvider()           = default;
        ~AuroraMcpProvider() override = default;

        std::string_view GetProviderId() const override;
        bool             Register(sky::mcp::McpRegistry &reg) override;
        void             Unregister(sky::mcp::McpRegistry &reg) override;
    };

} // namespace sky::aurora::editor
