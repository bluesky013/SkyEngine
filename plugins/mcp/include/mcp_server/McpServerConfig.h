//
// Created on 2026/12/15.
//

#pragma once

#include <mcp/McpStatus.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace sky::mcp {

    struct McpServerConfig {
        std::string       projectRoot;
        std::string       endpointFilePath;
        std::string       endpointAddress;
        std::string       hostAppName           = "SkyEngine";
        McpPermissionTier maxPermissionTier     = McpPermissionTier::EDITOR_SAFE;
        size_t            maxPayloadBytes       = 4u * 1024u * 1024u;
        size_t            maxQueueDepth         = 256u;
        double            defaultFrameBudgetMs  = 4.0;
        uint32_t          defaultRequestTimeoutMs = 10000u;
        uint32_t          maxRequestTimeoutMs   = 60000u;
        bool              enableCoreProviders   = true;
    };

} // namespace sky::mcp
