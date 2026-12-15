//
// Created on 2026/12/15.
//

#pragma once

#include <mcp_ipc/McpIpc.h>

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <istream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace sky::mcp {

    // Manages endpoint discovery, sky/auth handshake, request correlation, and reconnect against local IPC.
    class EngineIpcSession {
    public:
        using NotificationCallback = std::function<void(std::string_view rawJsonRpcLine)>;

        explicit EngineIpcSession(std::filesystem::path endpointFile, NotificationCallback onNotification = {});
        ~EngineIpcSession();

        EngineIpcSession(const EngineIpcSession &)            = delete;
        EngineIpcSession &operator=(const EngineIpcSession &) = delete;

        bool EnsureConnected(std::string &outError, uint32_t connectTimeoutMs = 2000);
        void Disconnect();

        // Sends a JSON-RPC 2.0 request using an internal integer id and returns the raw JSON-RPC response line.
        bool ForwardRequest(std::string_view method,
                            std::string_view paramsJson,
                            std::string     &outResponseLine,
                            std::string     &outError,
                            uint32_t         timeoutMs = 30000);

    private:
        struct Waiter {
            std::mutex              mutex;
            std::condition_variable cv;
            bool                    done = false;
            bool                    ok   = false;
            std::string             responseLine;
        };

        struct EndpointKey {
            std::string endpoint;
            std::string token;
            uint64_t    pid = 0;

            bool operator==(const EndpointKey &other) const
            {
                return endpoint == other.endpoint && token == other.token && pid == other.pid;
            }
        };

        uint64_t AllocId();
        void     ReaderLoop(const std::shared_ptr<IMcpClientConnection> &activeConn);

        std::filesystem::path endpointFile;
        NotificationCallback  onNotification;

        std::mutex                                               sessionMutex;
        std::shared_ptr<IMcpClientConnection>                    conn;
        std::thread                                              readerThread;
        EndpointKey                                              connectedKey;
        uint64_t                                                 nextId = 1;
        std::unordered_map<uint64_t, std::shared_ptr<Waiter>>    pending;
    };

    // Thin native C++ MCP stdio bridge: owns stdin/stdout exclusively and relays JSON-RPC 2.0 to local IPC.
    class SkyMcpStdioBridge {
    public:
        using WriteLineCallback = std::function<void(std::string_view line)>;

        explicit SkyMcpStdioBridge(std::filesystem::path endpointFile, WriteLineCallback writeLine = {});
        ~SkyMcpStdioBridge();

        // Processes one JSON-RPC 2.0 input line; returns true and sets outReply when a reply should be emitted.
        bool HandleLine(std::string_view line, std::string &outReply);

        int RunStdio(std::istream &in);

    private:
        void EmitLine(std::string_view line);

        std::mutex        writeMutex;
        WriteLineCallback writeLine;
        EngineIpcSession  session;
    };

    std::filesystem::path ResolveMcpEndpointFile(std::string_view projectDir, std::string_view endpointFile);

} // namespace sky::mcp
