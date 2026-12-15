//
// Created on 2026/12/15.
//

#pragma once

#include <mcp/McpStatus.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace sky::mcp {

    struct McpTransportCallbacks {
        std::function<void(uint64_t clientId, std::string_view line)> onLine;
        std::function<void(uint64_t clientId)>                        onOversized;
        std::function<void(uint64_t clientId)>                        onDisconnect;
    };

    class IMcpTransport {
    public:
        IMcpTransport()          = default;
        virtual ~IMcpTransport() = default;

        virtual McpStatus Start(const std::string     &endpointAddress,
                                size_t                 maxPayloadBytes,
                                McpTransportCallbacks  callbacks) = 0;
        virtual void      Stop()                                  = 0;
        virtual bool      SendLine(uint64_t clientId, std::string_view line) = 0;
        virtual void      BroadcastLine(std::string_view line)    = 0;
        virtual void      CloseClient(uint64_t clientId)          = 0;
    };

    std::unique_ptr<IMcpTransport> CreatePlatformMcpTransport();
    bool                           GenerateCryptoRandomTokenHex(std::string &outHex);
    std::string                    MakeDefaultEndpointAddress(uint64_t sequence);
    uint64_t                       GetCurrentProcessIdPortable();

} // namespace sky::mcp
