//
// Created on 2026/12/15.
//

#pragma once

#include <framework/console/CommandShell.h>
#include <mcp/IMcpProvider.h>
#include <mcp/McpStatus.h>

#include <string>

namespace sky::mcp {

    // Editor-free core MCP provider exposing reflection, console/CVar, engine info, and opt-in script eval.
    class CoreMcpProvider final : public IMcpProvider {
    public:
        CoreMcpProvider(std::string hostAppName, McpPermissionTier maxTier);
        ~CoreMcpProvider() override = default;

        std::string_view GetProviderId() const override;
        bool             Register(McpRegistry &reg) override;
        void             Unregister(McpRegistry &reg) override;

    private:
        std::string       hostAppName;
        McpPermissionTier maxTier = McpPermissionTier::EDITOR_SAFE;
        CommandShell      commandShell;
    };

} // namespace sky::mcp
