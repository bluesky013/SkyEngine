//
// Created on 2026/12/13.
//

#include <network/control/ControlPlaneService.h>

#include <cctype>
#include <charconv>
#include <cstdio>
#include <limits>
#include <sstream>

namespace sky::net {

    namespace {

        // Extracts a parameter from either "k=v&..." query/form text or a flat JSON object body.
        std::string ExtractParam(std::string_view source, std::string_view key)
        {
            if (source.empty() || key.empty()) {
                return {};
            }
            // 1) Try JSON "key":"value" or "key":number
            const std::string quotedKey = "\"" + std::string(key) + "\"";
            const size_t jsonPos = source.find(quotedKey);
            if (jsonPos != std::string_view::npos) {
                size_t p = source.find(':', jsonPos + quotedKey.size());
                if (p != std::string_view::npos) {
                    ++p;
                    while (p < source.size() && (source[p] == ' ' || source[p] == '\t')) {
                        ++p;
                    }
                    if (p < source.size() && source[p] == '"') {
                        ++p;
                        const size_t end = source.find('"', p);
                        if (end != std::string_view::npos) {
                            return std::string(source.substr(p, end - p));
                        }
                    } else if (p < source.size()) {
                        size_t end = p;
                        while (end < source.size() && source[end] != ',' && source[end] != '}' &&
                               source[end] != ' ' && source[end] != '\r' && source[end] != '\n') {
                            ++end;
                        }
                        return std::string(source.substr(p, end - p));
                    }
                }
            }
            // 2) Try key=value pairs separated by '&'
            size_t pos = 0;
            while (pos < source.size()) {
                const size_t amp = source.find('&', pos);
                const std::string_view pair =
                    amp == std::string_view::npos ? source.substr(pos) : source.substr(pos, amp - pos);
                const size_t eq = pair.find('=');
                if (eq != std::string_view::npos && pair.substr(0, eq) == key) {
                    return std::string(pair.substr(eq + 1));
                }
                if (amp == std::string_view::npos) {
                    break;
                }
                pos = amp + 1;
            }
            return {};
        }

        bool ParseU64(std::string_view text, uint64_t &out)
        {
            if (text.empty()) {
                return false;
            }
            uint64_t value = 0;
            const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
            if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
                return false;
            }
            out = value;
            return true;
        }

        std::string FindParam(const ControlHttpRequest &req, std::string_view key)
        {
            std::string val = ExtractParam(req.body, key);
            if (val.empty()) {
                val = ExtractParam(req.query, key);
            }
            return val;
        }

        bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size()) {
                return false;
            }
            for (size_t i = 0; i < a.size(); ++i) {
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
                    return false;
                }
            }
            return true;
        }

        std::string_view TrimAscii(std::string_view sv)
        {
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
                sv.remove_prefix(1);
            }
            while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
                sv.remove_suffix(1);
            }
            return sv;
        }

        bool ConstantTimeEquals(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size()) {
                return false;
            }
            uint8_t diff = 0;
            for (size_t i = 0; i < a.size(); ++i) {
                diff |= static_cast<uint8_t>(a[i] ^ b[i]);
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

    std::string ControlPlaneService::FormatPrometheusMetrics() const
    {
        const NetworkHostStats stats = host.GetStats();
        std::ostringstream oss;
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
            << "sky_repl_tick_duration_ms " << appMetrics.tickDurationMs << "\n"
            << "# TYPE sky_repl_entities gauge\n"
            << "sky_repl_entities " << appMetrics.replicatedEntities << "\n"
            << "# TYPE sky_net_pool_hits_total counter\n"
            << "sky_net_pool_hits_total " << stats.poolHits << "\n"
            << "# TYPE sky_net_pool_misses_total counter\n"
            << "sky_net_pool_misses_total " << stats.poolMisses << "\n"
            << "# TYPE sky_net_io_lanes gauge\n"
            << "sky_net_io_lanes " << stats.laneCount << "\n"
            << "# TYPE sky_net_worker_threads gauge\n"
            << "sky_net_worker_threads " << appMetrics.workerThreads << "\n"
            << "# TYPE sky_net_max_lane_queue_depth gauge\n"
            << "sky_net_max_lane_queue_depth " << appMetrics.maxLaneQueueDepth << "\n"
            << "# TYPE sky_net_rpc_sent_total counter\n"
            << "sky_net_rpc_sent_total " << appMetrics.rpcSent << "\n"
            << "# TYPE sky_net_rpc_received_total counter\n"
            << "sky_net_rpc_received_total " << appMetrics.rpcReceived << "\n"
            << "# TYPE sky_net_rpc_rejected_total counter\n"
            << "sky_net_rpc_rejected_total " << appMetrics.rpcRejected << "\n";
        return oss.str();
    }

    bool ControlPlaneService::IsAdminAuthorized(const ControlHttpRequest &request) const
    {
        if (adminBearerToken.empty()) {
            return true;
        }
        constexpr std::string_view PREFIX = "Bearer ";
        if (request.authorization.size() <= PREFIX.size()) {
            return false;
        }
        if (!EqualsIgnoreCaseAscii(std::string_view(request.authorization).substr(0, PREFIX.size()), PREFIX)) {
            return false;
        }
        return ConstantTimeEquals(std::string_view(request.authorization).substr(PREFIX.size()), adminBearerToken);
    }

    ControlHttpResponse ControlPlaneService::HandleRequest(const ControlHttpRequest &request)
    {
        if (request.method == "GET" && request.path == "/healthz") {
            const uint64_t now = host.Now();
            const bool healthy = lastTickMs == 0 || (now >= lastTickMs && now - lastTickMs <= healthTimeoutMs);
            return healthy ? JsonResponse(200, "OK", "{\"status\":\"ok\"}\n")
                           : JsonResponse(503, "Service Unavailable", "{\"status\":\"stalled\"}\n");
        }

        if (request.method == "GET" && request.path == "/readyz") {
            const NetworkLifecycle state = host.GetLifecycleState();
            if (ready && state == NetworkLifecycle::Accepting) {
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
            if (!IsAdminAuthorized(request)) {
                return JsonResponse(401, "Unauthorized", "{\"error\":\"unauthorized\"}\n");
            }
            uint64_t timeoutMs = 0;
            ParseU64(FindParam(request, "timeoutMs"), timeoutMs);
            const uint32_t clampedTimeout = timeoutMs > std::numeric_limits<uint32_t>::max()
                                                ? std::numeric_limits<uint32_t>::max()
                                                : static_cast<uint32_t>(timeoutMs);
            host.DrainToClosed(clampedTimeout);

            uint32_t redirected = 0;
            const std::string targetText = FindParam(request, "target");
            if (!targetText.empty()) {
                const NetworkAddress target = NetworkAddress::Parse(targetText);
                if (!target.IsValid()) {
                    return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_target\"}\n");
                }
                redirected = RedirectAll(host, target);
            }
            return JsonResponse(200, "OK",
                                "{\"status\":\"draining\",\"redirected\":" + std::to_string(redirected) + "}\n");
        }

        if (request.method == "POST" && request.path == "/admin/redirect") {
            if (!IsAdminAuthorized(request)) {
                return JsonResponse(401, "Unauthorized", "{\"error\":\"unauthorized\"}\n");
            }
            const NetworkAddress target = NetworkAddress::Parse(FindParam(request, "target"));
            if (!target.IsValid()) {
                return JsonResponse(400, "Bad Request", "{\"error\":\"invalid_target\"}\n");
            }
            uint64_t sessionValue = 0;
            uint32_t redirected   = 0;
            if (ParseU64(FindParam(request, "session"), sessionValue) && sessionValue != 0) {
                const ConnectionId conn = host.GetConnection(SessionId{sessionValue});
                if (IsValid(conn) && host.RedirectTo(conn, target) == NetResult::Ok) {
                    redirected = 1;
                }
            } else {
                redirected = RedirectAll(host, target);
            }
            return JsonResponse(200, "OK",
                                "{\"status\":\"redirected\",\"count\":" + std::to_string(redirected) + "}\n");
        }

        return JsonResponse(404, "Not Found", "{\"error\":\"not_found\"}\n");
    }

    bool ControlPlaneService::ParseHttpRequest(std::string_view raw, ControlHttpRequest &out)
    {
        const size_t headerEnd = raw.find("\r\n\r\n");
        const size_t lineEnd   = raw.find("\r\n");
        if (headerEnd == std::string_view::npos || lineEnd == std::string_view::npos || lineEnd > headerEnd) {
            return false;
        }
        const std::string_view requestLine = raw.substr(0, lineEnd);
        const size_t sp1 = requestLine.find(' ');
        if (sp1 == std::string_view::npos) {
            return false;
        }
        const size_t sp2 = requestLine.find(' ', sp1 + 1);
        if (sp2 == std::string_view::npos) {
            return false;
        }

        ControlHttpRequest parsed;
        parsed.method = std::string(requestLine.substr(0, sp1));
        const std::string_view fullTarget = requestLine.substr(sp1 + 1, sp2 - (sp1 + 1));
        const size_t q = fullTarget.find('?');
        if (q == std::string_view::npos) {
            parsed.path = std::string(fullTarget);
        } else {
            parsed.path  = std::string(fullTarget.substr(0, q));
            parsed.query = std::string(fullTarget.substr(q + 1));
        }

        // Extract Authorization header case-insensitively.
        size_t pos = lineEnd + 2u;
        while (pos < headerEnd) {
            size_t nl = raw.find("\r\n", pos);
            if (nl == std::string_view::npos || nl > headerEnd) {
                nl = headerEnd;
            }
            const std::string_view line  = raw.substr(pos, nl - pos);
            const size_t           colon = line.find(':');
            if (colon != std::string_view::npos &&
                EqualsIgnoreCaseAscii(TrimAscii(line.substr(0, colon)), "Authorization")) {
                parsed.authorization = std::string(TrimAscii(line.substr(colon + 1u)));
            }
            pos = nl + 2u;
        }

        if (headerEnd + 4 <= raw.size()) {
            parsed.body = std::string(raw.substr(headerEnd + 4));
        }
        out = std::move(parsed);
        return true;
    }

    std::string ControlPlaneService::FormatHttpResponse(const ControlHttpResponse &response)
    {
        std::ostringstream oss;
        oss << "HTTP/1.1 " << response.statusCode << " " << response.statusText << "\r\n"
            << "Content-Type: " << response.contentType << "\r\n"
            << "Content-Length: " << response.body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << response.body;
        return oss.str();
    }

} // namespace sky::net
