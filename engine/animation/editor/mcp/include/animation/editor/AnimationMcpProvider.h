#pragma once

#include <mcp/IMcpProvider.h>

#include <string_view>

namespace sky::animation::editor {

    // UI-free Animation MCP provider exposing skeleton/socket, auto-skinning, clip frame generation,
    // Graph v3 authoring, scene attachment binding, and runtime telemetry. Registered by AnimationEditorModule.
    class AnimationMcpProvider final : public sky::mcp::IMcpProvider {
    public:
        AnimationMcpProvider()           = default;
        ~AnimationMcpProvider() override = default;

        std::string_view GetProviderId() const override;
        bool             Register(sky::mcp::McpRegistry &reg) override;
        void             Unregister(sky::mcp::McpRegistry &reg) override;
    };

} // namespace sky::animation::editor
