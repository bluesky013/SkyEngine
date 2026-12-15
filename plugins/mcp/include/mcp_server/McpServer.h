//
// Created on 2026/12/15.
//

#pragma once

#include <mcp/McpStatus.h>
#include <mcp/McpTypes.h>
#include <mcp_server/McpServerConfig.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace sky::mcp {

    class CoreMcpProvider;
    class IMcpTransport;

    // Local-only authenticated JSON-RPC 2.0 IPC host pumping MCP requests on main-thread safe points.
    class McpServer {
    public:
        McpServer();
        ~McpServer();

        McpServer(const McpServer &)            = delete;
        McpServer &operator=(const McpServer &) = delete;

        McpStatus Start(const McpServerConfig &config);
        void      Shutdown();
        bool      IsRunning() const;

        // Executes queued tool/resource requests on the main thread within the time budget (ms) and sweeps timeouts.
        size_t Pump(double budgetMs = -1.0);

        void NotifyResourceUpdated(std::string_view uri);

        // Republishes `<projectRoot>/.sky/mcp-endpoint.json` when the editor opens or switches projects.
        bool UpdateProjectRoot(std::string_view projectRoot);

        std::string       GetEndpointAddress() const;
        std::string       GetEndpointFilePath() const;
        std::string       GetBearerToken() const;
        McpPermissionTier GetMaxPermissionTier() const;

    private:
        struct QueuedRequest;
        struct AsyncPendingEntry;

        void HandleIncomingLine(uint64_t clientId, std::string_view line);
        void HandleClientDisconnected(uint64_t clientId);
        void HandleOversizedLine(uint64_t clientId);
        void SendJsonRpcError(uint64_t clientId, uint64_t requestId, bool hasId, const McpStatus &status, int32_t jsonRpcCodeOverride = 0);
        void SendToolResult(uint64_t clientId, uint64_t requestId, const McpToolResult &result);
        void SendResourceResult(uint64_t clientId, uint64_t requestId, const McpResourceResult &result);
        void SweepTimedOutPendingRequests();
        void CancelAllPendingRequests();
        bool PublishEndpointFileLocked();
        void RemoveEndpointFileLocked();

        McpServerConfig config;

        mutable std::mutex endpointMutex;
        std::string        resolvedEndpointAddress;
        std::string        resolvedEndpointFile;
        std::string        bearerToken;

        std::unique_ptr<IMcpTransport>   transport;
        std::unique_ptr<CoreMcpProvider> coreProvider;
        std::atomic<bool>                running{false};
        std::atomic<uint64_t>            nextPendingToken{1};

        mutable std::mutex           authMutex;
        std::unordered_set<uint64_t> authenticatedClients;

        mutable std::mutex                         queueMutex;
        std::deque<std::unique_ptr<QueuedRequest>> requestQueue;

        mutable std::mutex                                               pendingMutex;
        std::unordered_map<uint64_t, std::shared_ptr<AsyncPendingEntry>> pendingAsync;
    };

} // namespace sky::mcp
