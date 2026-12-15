//
// Created on 2026/12/15.
//

#pragma once

#include <mcp/McpStatus.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace sky::mcp {

    constexpr uint32_t MCP_IPC_PROTOCOL_VERSION = 1u;

    struct McpTransportCallbacks {
        std::function<void(uint64_t clientId, std::string_view line)> onLine;
        std::function<void(uint64_t clientId)>                        onOversized;
        std::function<void(uint64_t clientId)>                        onDisconnect;
    };

    // Server-side local-only IPC listener (Win32 Named Pipe / POSIX UDS).
    class IMcpTransport {
    public:
        IMcpTransport()          = default;
        virtual ~IMcpTransport() = default;

        virtual McpStatus Start(const std::string    &endpointAddress,
                                size_t                maxPayloadBytes,
                                McpTransportCallbacks callbacks)             = 0;
        virtual void      Stop()                                             = 0;
        virtual bool      SendLine(uint64_t clientId, std::string_view line) = 0;
        virtual void      BroadcastLine(std::string_view line)               = 0;
        virtual void      CloseClient(uint64_t clientId)                     = 0;
    };

    // Client-side local-only IPC connection used by native SkyMcpBridge and tests.
    class IMcpClientConnection {
    public:
        IMcpClientConnection()          = default;
        virtual ~IMcpClientConnection() = default;

        virtual bool Connect(const std::string &endpointAddress, uint32_t timeoutMs = 2000) = 0;
        virtual bool SendLine(std::string_view line)                                        = 0;
        // Blocks until a complete newline-delimited frame arrives, timeoutMs elapses (0 = wait forever), or EOF/cancel.
        virtual bool ReadLine(std::string &outLine, uint32_t timeoutMs = 0)                 = 0;
        virtual void Cancel()                                                               = 0;
        virtual void Close()                                                                = 0;
        virtual bool IsOpen() const                                                         = 0;
    };

    struct McpEndpointInfo {
        uint32_t    protocolVersion = MCP_IPC_PROTOCOL_VERSION;
        std::string transport;
        std::string endpoint;
        std::string token;
        uint64_t    pid = 0;
        std::string hostApp;
        std::string maxTier;
    };

    std::unique_ptr<IMcpTransport>        CreatePlatformMcpTransport();
    std::unique_ptr<IMcpClientConnection> CreatePlatformMcpClient();

    bool        GenerateCryptoRandomTokenHex(std::string &outHex);
    std::string MakeDefaultEndpointAddress(uint64_t sequence);
    uint64_t    GetCurrentProcessIdPortable();
    bool        IsProcessAlivePortable(uint64_t pid);
    bool        WritePrivateFileAtomic(const std::filesystem::path &targetPath, std::string_view content);

    bool SaveMcpEndpointFile(const std::filesystem::path &targetPath, const McpEndpointInfo &info);
    bool LoadMcpEndpointFile(const std::filesystem::path &targetPath, McpEndpointInfo &outInfo, bool requireAlivePid = true);

} // namespace sky::mcp
