//
// Created on 2026/12/13.
//

#pragma once

#include <network/NetworkHost.h>

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>

namespace sky::net {

    struct ControlHttpRequest {
        std::string method;
        std::string path;
        std::string query;
        std::string body;
        std::string authorization;
    };

    struct ControlHttpResponse {
        uint16_t    statusCode  = 200;
        std::string statusText  = "OK";
        std::string contentType = "application/json; charset=utf-8";
        std::string body;
    };

    struct ControlAppMetrics {
        double   tickDurationMs     = 0.0;
        uint32_t replicatedEntities = 0;
        uint64_t rpcSent            = 0;
        uint64_t rpcReceived        = 0;
        uint64_t rpcRejected        = 0;
        uint32_t workerThreads      = 1;
        uint32_t maxLaneQueueDepth  = 0;
    };

    // Orchestrator control plane: health/ready probes, Prometheus metrics, and fail-closed admin drain/redirect.
    class ControlPlaneService {
    public:
        explicit ControlPlaneService(NetworkHost &host, uint32_t healthTimeoutMs = 5000);

        void SetReady(bool isReady);
        bool IsReady() const;
        void SetAdminBearerToken(std::string token);
        void NotifyTick(uint64_t nowMs);
        void UpdateAppMetrics(const ControlAppMetrics &metrics);

        // When enabled, admin mutations are queued and executed on the game thread via DrainPendingCommands().
        void     SetDeferAdminCommands(bool defer);
        uint32_t DrainPendingCommands();

        ControlHttpResponse HandleRequest(const ControlHttpRequest &request);
        std::string         FormatPrometheusMetrics() const;

        static bool        ParseHttpRequest(std::string_view raw, ControlHttpRequest &out);
        static std::string FormatHttpResponse(const ControlHttpResponse &response);

    private:
        enum class AuthCheckResult : uint8_t {
            Authorized = 0,
            TokenNotConfigured,
            Unauthorized,
            Count
        };

        struct PendingAdminCommand {
            enum class Kind : uint8_t { Drain, Redirect, Count } kind = Kind::Drain;
            uint32_t       timeoutMs = 0;
            bool           hasTarget = false;
            NetworkAddress target;
            SessionId      session   = INVALID_SESSION_ID;
        };

        AuthCheckResult CheckAdminAuth(const ControlHttpRequest &request) const;
        bool            RequireAdminAuth(const ControlHttpRequest &request, ControlHttpResponse &errorOut) const;
        uint32_t        ExecuteRedirect(const NetworkAddress &target, SessionId session);

        NetworkHost        &host;
        uint32_t            healthTimeoutMs = 5000;
        mutable std::mutex  stateMutex;
        bool                ready               = true;
        bool                deferAdminCommands  = false;
        bool                hasTicked           = false;
        uint64_t            lastTickMs          = 0;
        std::string         adminBearerToken;
        ControlAppMetrics   appMetrics{};
        std::deque<PendingAdminCommand> pendingCommands;
    };

} // namespace sky::net
