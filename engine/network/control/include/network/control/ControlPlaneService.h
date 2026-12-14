//
// Created on 2026/12/13.
//

#pragma once

#include <network/NetworkHost.h>

#include <cstdint>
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

    // Framework-free orchestrator control plane: health/ready probes, Prometheus metrics, and admin drain/redirect.
    class ControlPlaneService {
    public:
        explicit ControlPlaneService(NetworkHost &host, uint32_t healthTimeoutMs = 5000);

        void SetReady(bool isReady) { ready = isReady; }
        bool IsReady() const { return ready; }
        void SetAdminBearerToken(std::string token) { adminBearerToken = std::move(token); }
        void NotifyTick(uint64_t nowMs) { lastTickMs = nowMs; }
        void UpdateAppMetrics(const ControlAppMetrics &metrics) { appMetrics = metrics; }

        ControlHttpResponse HandleRequest(const ControlHttpRequest &request);
        std::string         FormatPrometheusMetrics() const;

        static bool        ParseHttpRequest(std::string_view raw, ControlHttpRequest &out);
        static std::string FormatHttpResponse(const ControlHttpResponse &response);

    private:
        bool IsAdminAuthorized(const ControlHttpRequest &request) const;

        NetworkHost      &host;
        uint32_t          healthTimeoutMs = 5000;
        bool              ready           = true;
        uint64_t          lastTickMs      = 0;
        std::string       adminBearerToken;
        ControlAppMetrics appMetrics{};
    };

} // namespace sky::net
