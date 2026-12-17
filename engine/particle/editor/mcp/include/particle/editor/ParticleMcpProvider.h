//
// Particle subsystem MCP provider (schema, inspect, create, edit, procedural sprite textures).
//

#pragma once

#include <mcp/IMcpProvider.h>

#include <string_view>

namespace sky::particle::editor {

    class ParticleMcpProvider final : public sky::mcp::IMcpProvider {
    public:
        ParticleMcpProvider()           = default;
        ~ParticleMcpProvider() override = default;

        std::string_view GetProviderId() const override;
        bool             Register(sky::mcp::McpRegistry &reg) override;
        void             Unregister(sky::mcp::McpRegistry &reg) override;
    };

} // namespace sky::particle::editor
