//
// Created on 2026/12/13.
//

#include <dedicated_server/control/ControlPlaneService.h>

#include "control/HttpUtil.h"

#include <rapidjson/document.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <locale>
#include <sstream>

namespace sky::net {

    namespace {

        constexpr size_t MAX_PENDING_COMMANDS = 64u;

        int HexDigitValue(char c)
        {
            if (c >= '0' && c <= '9') {
                return c - '0';
            }
            if (c >= 'a' && c <= 'f') {
                return 10 + (c - 'a');
            }
            if (c >= 'A' && c <= 'F') {
                return 10 + (c - 'A');
            }
            return -1;
        }

        bool UrlDecode(std::string_view encoded, std::string &out)
        {
            out.clear();
            out.reserve(encoded.size());
            for (size_t i = 0; i < encoded.size(); ++i) {
                const char c = encoded[i];
                if (c == '+') {
                    out.push_back(' ');
                } else if (c == '%') {
                    if (i + 2u >= encoded.size()) {
                        return false;
                    }
                    const int hi = HexDigitValue(encoded[i + 1u]);
                    const int lo = HexDigitValue(encoded[i + 2u]);
                    if (hi < 0 || lo < 0) {
                        return false;
                    }
                    out.push_back(static_cast<char>((hi << 4) | lo));
                    i += 2u;
                } else {
                    out.push_back(c);
                }
            }
            return true;
        }

        bool ExtractQueryParam(std::string_view source, std::string_view key, std::string &out, bool &found)
        {
            found = false;
            out.clear();
            if (source.empty() || key.empty()) {
                return true;
            }
            size_t pos = 0;
            while (pos < source.size()) {
                const size_t           amp = source.find('&', pos);
                const std::string_view pair =
                    amp == std::string_view::npos ? source.substr(pos) : source.substr(pos, amp - pos);
                const size_t eq = pair.find('=');
                if (eq != std::string_view::npos && pair.substr(0, eq) == key) {
                    found = true;
                    return UrlDecode(pair.substr(eq + 1u), out);
                }
                if (amp == std::string_view::npos) {
                    break;
                }
                pos = amp + 1u;
            }
            return true;
        }

        struct RequestParams {
            rapidjson::Document jsonDoc;
            bool                isJson = false;
            std::string_view    formBody;
            std::string_view    query;

            bool Init(const ControlHttpRequest &req)
            {
                query = req.query;
                const std::string_view trimmed = http_detail::TrimAscii(req.body);
                if (trimmed.empty()) {
                    return true;
                }
                if (trimmed.front() == '{') {
                    jsonDoc.Parse<rapidjson::kParseIterativeFlag>(trimmed.data(), trimmed.size());
                    if (jsonDoc.HasParseError() || !jsonDoc.IsObject()) {
                        return false;
                    }
                    isJson = true;
                    return true;
                }
                formBody = trimmed;
                return true;
            }

            bool ReadString(const char *key, std::string &out, bool &found) const
            {
                found = false;
                out.clear();
                if (isJson && jsonDoc.HasMember(key)) {
                    const auto &val = jsonDoc[key];
                    if (!val.IsString()) {
                        return false;
                    }
                    found = true;
                    out.assign(val.GetString(), val.GetStringLength());
                    return true;
                }
                if (!formBody.empty()) {
                    if (!ExtractQueryParam(formBody, key, out, found)) {
                        return false;
                    }
                    if (found) {
                        return true;
                    }
                }
                return ExtractQueryParam(query, key, out, found);
            }

            bool ReadU64(const char *key, uint64_t &out, bool &found) const
            {
                found = false;
                out   = 0;
                if (isJson && jsonDoc.HasMember(key)) {
                    const auto &val = jsonDoc[key];
                    found           = true;
                    if (val.IsUint64()) {
                        out = val.GetUint64();
                        return true;
                    }
                    if (val.IsString()) {
                        return http_detail::ParseU64(std::string_view(val.GetString(), val.GetStringLength()), out);
                    }
                    return false;
                }
                std::string raw;
                if (!formBody.empty()) {
                    if (!ExtractQueryParam(formBody, key, raw, found)) {
                        return false;
                    }
                    if (found) {
                        return http_detail::ParseU64(raw, out);
                    }
                }
                if (!ExtractQueryParam(query, key, raw, found)) {
                    return false;
                }
                return !found || http_detail::ParseU64(raw, out);
            }
        };

        // Constant-time equality over max(len(a), len(b)) without leaking length via early exit.
        bool ConstantTimeEquals(std::string_view a, std::string_view b)
        {
            const size_t maxLen = std::max(a.size(), b.size());
            uint64_t     diff   = static_cast<uint64_t>(a.size() ^ b.size());
            for (size_t i = 0; i < maxLen; ++i) {
                const uint8_t ca = i < a.size() ? static_cast<uint8_t>(a[i]) : 0u;
                const uint8_t cb = i < b.size() ? static_cast<uint8_t>(b[i]) : 0u;
                diff |= static_cast<uint64_t>(ca ^ cb);
            }
            return diff == 0u;
        }

        ControlHttpResponse JsonResponse(uint16_t code, const char *status, std::string body)
        {
            return ControlHttpResponse{code, status, "application/json; charset=utf-8", std::move(body)};
        }

        uint32_t RedirectAll(NetworkHost &host, const NetworkAddress &target)
        {
            uint32_t redirected = 0;
            for (const ConnectionId conn : host.GetActiveConnections()) {
                if (host.RedirectTo(conn, target) == NetResult::Ok) {
                    ++redirected;
                }
            }
            return redirected;
        }

    } // namespace

    ControlPlaneService::ControlPlaneService(NetworkHost &host, uint32_t healthTimeoutMs)
        : host(host), healthTimeoutMs(healthTimeoutMs)
    {
    }

    void ControlPlaneService::SetReady(bool isReady)
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        ready = isReady;
    }

    bool ControlPlaneService::IsReady() const
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        return ready;
    }

    void ControlPlaneService::SetAdminBearerToken(std::string token)
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        adminBearerToken = std::move(token);
    }

    void ControlPlaneService::NotifyTick(uint64_t nowMs)
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        hasTicked  = true;
        lastTickMs = nowMs;
    }

    void ControlPlaneService::UpdateAppMetrics(const ControlAppMetrics &metrics)
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        appMetrics = metrics;
    }

    void ControlPlaneService::SetDeferAdminCommands(bool defer)
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        deferAdminCommands = defer;
    }

    uint32_t ControlPlaneService::ExecuteRedirect(const NetworkAddress &target, SessionId session)
    {
        if (IsValid(session)) {
            const ConnectionId conn = host.GetConnection(session);
            return (IsValid(conn) && host.RedirectTo(conn, target) == NetResult::Ok) ? 1u : 0u;
        }
        return RedirectAll(host, target);
    }

    uint32_t ControlPlaneService::DrainPendingCommands()
    {
        std::deque<PendingAdminCommand> local;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            local.swap(pendingCommands);
        }
        uint32_t executed = 0;
        for (const auto &cmd : local) {
            if (cmd.kind == PendingAdminCommand::Kind::Drain) {
                host.DrainToClosed(cmd.timeoutMs);
                if (cmd.hasTarget) {
                    (void)RedirectAll(host, cmd.target);
                }
            } else {
                (void)ExecuteRedirect(cmd.target, cmd.session);
            }
            ++executed;
        }
        return executed;
    }

    std::string ControlPlaneService::FormatPrometheusMetrics() const
    {
        const NetworkHostStats stats = host.GetStats();
        ControlAppMetrics      metrics{};
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            metrics = appMetrics;
        }
        const double tickMs = std::isfinite(metrics.tickDurationMs) && metrics.tickDurationMs >= 0.0
                                  ? metrics.tickDurationMs
                                  : 0.0;

        std::ostringstream oss;
        oss.imbue(std::locale::classic());
        oss << "# TYPE sky_net_active_connections gauge\n"
            << "sky_net_active_connections " << stats.activeConnections << "\n"
            << "# TYPE sky_net_rtt_ms gauge\n"
            << "sky_net_rtt_ms " << stats.rttMs << "\n"
            << "# TYPE sky_net_bytes_in_total counter\n"
            << "sky_net_bytes_in_total " << stats.bytesIn << "\n"
            << "# TYPE sky_net_bytes_out_total counter\n"
            << "sky_net_bytes_out_total " << stats.bytesOut << "\n"
            << "# TYPE sky_net_messages_dropped_total counter\n"
            << "sky_net_messages_dropped_total " << stats.messagesDropped << "\n"
            << "# TYPE sky_net_protocol_errors_total counter\n"
            << "sky_net_protocol_errors_total " << stats.protocolErrors << "\n"
            << "# TYPE sky_net_reconnect_attempts_total counter\n"
            << "sky_net_reconnect_attempts_total " << stats.reconnectAttempts << "\n"
            << "# TYPE sky_net_lifecycle_state gauge\n"
            << "sky_net_lifecycle_state " << static_cast<uint32_t>(host.GetLifecycleState()) << "\n"
            << "# TYPE sky_repl_tick_duration_ms gauge\n"
            << "sky_repl_tick_duration_ms " << tickMs << "\n"
            << "# TYPE sky_repl_entities gauge\n"
            << "sky_repl_entities " << metrics.replicatedEntities << "\n"
            << "# TYPE sky_net_pool_hits_total counter\n"
            << "sky_net_pool_hits_total " << stats.poolHits << "\n"
            << "# TYPE sky_net_pool_misses_total counter\n"
            << "sky_net_pool_misses_total " << stats.poolMisses << "\n"
            << "# TYPE sky_net_io_lanes gauge\n"
            << "sky_net_io_lanes " << stats.laneCount << "\n"
            << "# TYPE sky_net_worker_threads gauge\n"
            << "sky_net_worker_threads " << metrics.workerThreads << "\n"
            << "# TYPE sky_net_max_lane_queue_depth gauge\n"
            << "sky_net_max_lane_queue_depth " << metrics.maxLaneQueueDepth << "\n"
            << "# TYPE sky_net_rpc_sent_total counter\n"
            << "sky_net_rpc_sent_total " << metrics.rpcSent << "\n"
            << "# TYPE sky_net_rpc_received_total counter\n"
            << "sky_net_rpc_received_total " << metrics.rpcReceived << "\n"
            << "# TYPE sky_net_rpc_rejected_total counter\n"
            << "sky_net_rpc_rejected_total " << metrics.rpcRejected << "\n";
        return oss.str();
    }

    ControlPlaneService::AuthCheckResult ControlPlaneService::CheckAdminAuth(const ControlHttpRequest &request) const
    {
        std::string token;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            token = adminBearerToken;
        }
        // Fail closed when no admin bearer token has been configured.
        if (token.empty()) {
            return AuthCheckResult::TokenNotConfigured;
        }
        constexpr std::string_view PREFIX = "Bearer ";
        if (request.authorization.size() <= PREFIX.size()) {
            return AuthCheckResult::Unauthorized;
        }
        if (!http_detail::EqualsIgnoreCaseAscii(std::string_view(request.authorization).substr(0, PREFIX.size()),
                                                PREFIX)) {
            return AuthCheckResult::Unauthorized;
        }
        return ConstantTimeEquals(std::string_view(request.authorization).substr(PREFIX.size()), token)
                   ? AuthCheckResult::Authorized
                   : AuthCheckResult::Unauthorized;
    }

    bool ControlPlaneService::RequireAdminAuth(const ControlHttpRequest &request, ControlHttpResponse &errorOut) const
    {
        const AuthCheckResult auth = CheckAdminAuth(request);
        if (auth == AuthCheckResult::TokenNotConfigured) {
            errorOut = JsonResponse(403, "Forbidden", "{\"error\":\"admin_token_not_configured\"}\n");
            return false;
        }
        if (auth != AuthCheckResult::Authorized) {
            errorOut = JsonResponse(401, "Unauthorized", "{\"error\":\"unauthorized\"}\n");
            return false;
        }
        return true;
    }

    ControlHttpResponse ControlPlaneService::HandleRequest(const ControlHttpRequest &request)
    {
        if (request.method == "GET" && request.path == "/healthz") {
            bool     ticked = false;
            uint64_t tickMs = 0;
            {
                std::lock_guard<std::mutex> lock(stateMutex);
                ticked = hasTicked;
                tickMs = lastTickMs;
            }
            const uint64_t now     = host.Now();
            const bool     healthy = ticked && now >= tickMs && (now - tickMs) <= healthTimeoutMs;
            return healthy ? JsonResponse(200, "OK", "{\"status\":\"ok\"}\n")
                           : JsonResponse(503, "Service Unavailable", "{\"status\":\"stalled\"}\n");
        }

        if (request.method == "GET" && request.path == "/readyz") {
            bool isReady = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex);
                isReady = ready;
            }
            const NetworkLifecycle state = host.GetLifecycleState();
            if (isReady && state == NetworkLifecycle::Accepting) {
                return JsonResponse(200, "OK", "{\"status\":\"ready\"}\n");
            }
            return JsonResponse(503, "Service Unavailable",
                                std::string("{\"status\":\"not_ready\",\"lifecycle\":\"") + ToString(state) + "\"}\n");
        }

        if (request.method == "GET" && request.path == "/metrics") {
            return ControlHttpResponse{200, "OK", "text/plain; version=0.0.4; charset=utf-8",
                                       FormatPrometheusMetrics()};
        }

        if (request.method == "POST" && request.path == "/admin/drain") {
            ControlHttpResponse authErr;
            if (!RequireAdminAuth(request, authErr)) {
                return authErr;
            }

            RequestParams params;
            if (!params.Init(request)) {
                return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_json\"}\n");
            }

            // Validate all parameters before mutating lifecycle state.
            uint64_t timeoutMs  = 0;
            bool     hasTimeout = false;
            if (!params.ReadU64("timeoutMs", timeoutMs, hasTimeout)) {
                return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_timeout\"}\n");
            }

            std::string    targetText;
            bool           hasTargetKey = false;
            if (!params.ReadString("target", targetText, hasTargetKey)) {
                return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_target\"}\n");
            }
            NetworkAddress target;
            const bool     hasTarget = hasTargetKey && !targetText.empty();
            if (hasTarget) {
                target = NetworkAddress::Parse(targetText);
                if (!target.IsValid()) {
                    return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_target\"}\n");
                }
            }

            const uint32_t clampedTimeout = timeoutMs > std::numeric_limits<uint32_t>::max()
                                                ? std::numeric_limits<uint32_t>::max()
                                                : static_cast<uint32_t>(timeoutMs);

            bool defer     = false;
            bool queueFull = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex);
                defer = deferAdminCommands;
                if (defer) {
                    if (pendingCommands.size() >= MAX_PENDING_COMMANDS) {
                        queueFull = true;
                    } else {
                        PendingAdminCommand cmd;
                        cmd.kind      = PendingAdminCommand::Kind::Drain;
                        cmd.timeoutMs = clampedTimeout;
                        cmd.hasTarget = hasTarget;
                        cmd.target    = target;
                        pendingCommands.push_back(std::move(cmd));
                    }
                }
            }
            if (queueFull) {
                return JsonResponse(503, "Service Unavailable", "{\"error\":\"command_queue_full\"}\n");
            }
            if (defer) {
                return JsonResponse(202, "Accepted", "{\"status\":\"drain_queued\"}\n");
            }

            host.DrainToClosed(clampedTimeout);
            const uint32_t redirected = hasTarget ? RedirectAll(host, target) : 0u;
            return JsonResponse(200, "OK",
                                "{\"status\":\"draining\",\"redirected\":" + std::to_string(redirected) + "}\n");
        }

        if (request.method == "POST" && request.path == "/admin/redirect") {
            ControlHttpResponse authErr;
            if (!RequireAdminAuth(request, authErr)) {
                return authErr;
            }

            RequestParams params;
            if (!params.Init(request)) {
                return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_json\"}\n");
            }

            std::string targetText;
            bool        hasTarget = false;
            if (!params.ReadString("target", targetText, hasTarget) || !hasTarget || targetText.empty()) {
                return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_target\"}\n");
            }
            const NetworkAddress target = NetworkAddress::Parse(targetText);
            if (!target.IsValid()) {
                return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_target\"}\n");
            }

            SessionId session      = INVALID_SESSION_ID;
            uint64_t  sessionValue = 0;
            bool      hasSession   = false;
            if (!params.ReadU64("session", sessionValue, hasSession)) {
                return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_session\"}\n");
            }
            if (hasSession) {
                if (sessionValue == 0u) {
                    return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_session\"}\n");
                }
                session = SessionId{sessionValue};
            }

            bool defer     = false;
            bool queueFull = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex);
                defer = deferAdminCommands;
                if (defer) {
                    if (pendingCommands.size() >= MAX_PENDING_COMMANDS) {
                        queueFull = true;
                    } else {
                        PendingAdminCommand cmd;
                        cmd.kind      = PendingAdminCommand::Kind::Redirect;
                        cmd.hasTarget = true;
                        cmd.target    = target;
                        cmd.session   = session;
                        pendingCommands.push_back(std::move(cmd));
                    }
                }
            }
            if (queueFull) {
                return JsonResponse(503, "Service Unavailable", "{\"error\":\"command_queue_full\"}\n");
            }
            if (defer) {
                return JsonResponse(202, "Accepted", "{\"status\":\"redirect_queued\"}\n");
            }

            const uint32_t redirected = ExecuteRedirect(target, session);
            return JsonResponse(200, "OK",
                                "{\"status\":\"redirected\",\"count\":" + std::to_string(redirected) + "}\n");
        }

        return JsonResponse(404, "Not Found", "{\"error\":\"not_found\"}\n");
    }

    bool ControlPlaneService::ParseHttpRequest(std::string_view raw, ControlHttpRequest &out)
    {
        const size_t headerEnd = raw.find("\r\n\r\n");
        if (headerEnd == std::string_view::npos) {
            return false;
        }
        http_detail::ParsedHttpHead head;
        if (http_detail::ParseHttpRequestHead(raw.substr(0, headerEnd), head) != http_detail::HttpHeadStatus::Ok) {
            return false;
        }
        const size_t bodyStart = headerEnd + 4u;
        const size_t bodyAvail = raw.size() - bodyStart;
        if (head.hasContentLength && bodyAvail < head.contentLength) {
            return false;
        }

        ControlHttpRequest parsed;
        parsed.method        = std::string(head.method);
        parsed.path          = std::string(head.path);
        parsed.query         = std::string(head.query);
        parsed.authorization = std::string(head.authorization);
        if (head.hasContentLength) {
            parsed.body = std::string(raw.substr(bodyStart, head.contentLength));
        } else if (bodyAvail > 0u) {
            parsed.body = std::string(raw.substr(bodyStart));
        }
        out = std::move(parsed);
        return true;
    }

    std::string ControlPlaneService::FormatHttpResponse(const ControlHttpResponse &response)
    {
        std::ostringstream oss;
        oss.imbue(std::locale::classic());
        oss << "HTTP/1.1 " << response.statusCode << " " << response.statusText << "\r\n"
            << "Content-Type: " << response.contentType << "\r\n"
            << "Content-Length: " << response.body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << response.body;
        return oss.str();
    }

} // namespace sky::net
