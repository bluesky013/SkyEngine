//
// Created on 2026/12/15.
//

#pragma once

#include <string_view>

namespace sky::mcp {

    class McpRegistry;

    // Implemented by core, editor, or plugin modules to expose MCP tools and resources.
    class IMcpProvider {
    public:
        IMcpProvider()          = default;
        virtual ~IMcpProvider() = default;

        virtual std::string_view GetProviderId() const       = 0;
        virtual bool             Register(McpRegistry &reg)  = 0;
        virtual void             Unregister(McpRegistry &reg) = 0;
    };

} // namespace sky::mcp
