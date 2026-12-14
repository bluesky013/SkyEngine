//
// Created on 2026/12/13.
//

#include <network/control/ControlPlaneService.h>

#include "Harness.h"

#include <gtest/gtest.h>

using namespace sky::net;
using namespace sky::net::test;

TEST(NetworkControlTest, HealthReadyMetricsAndAdminDrainRedirect)
{
    uint64_t nowMs = 1000;
    NetPair pair;
    pair.ConnectAndSettle();
    pair.server->SetClock([&]() { return nowMs; });

    ControlPlaneService control(*pair.server, 500);
    control.NotifyTick(nowMs);
    control.UpdateAppMetrics(ControlAppMetrics{1.75, 42u});

    // Healthy & ready initially.
    EXPECT_EQ(control.HandleRequest({"GET", "/healthz", "", ""}).statusCode, 200u);
    EXPECT_EQ(control.HandleRequest({"GET", "/readyz", "", ""}).statusCode, 200u);

    // Metrics expose Prometheus counters/gauges.
    const ControlHttpResponse metrics = control.HandleRequest({"GET", "/metrics", "", ""});
    EXPECT_EQ(metrics.statusCode, 200u);
    EXPECT_NE(metrics.body.find("sky_net_active_connections 1"), std::string::npos);
    EXPECT_NE(metrics.body.find("sky_repl_entities 42"), std::string::npos);

    // Stalled main loop flips /healthz to 503.
    nowMs = 2000;
    EXPECT_EQ(control.HandleRequest({"GET", "/healthz", "", ""}).statusCode, 503u);
    control.NotifyTick(nowMs);
    EXPECT_EQ(control.HandleRequest({"GET", "/healthz", "", ""}).statusCode, 200u);

    // Admin drain with redirect target transitions to Draining and redirects connected clients.
    bool redirected = false;
    NetworkAddress redirectTarget;
    pair.client->AddRedirectObserver([&](const NetworkAddress &addr, SessionId, const ResumeToken &) {
        redirected     = true;
        redirectTarget = addr;
    });

    const ControlHttpResponse drainResp =
        control.HandleRequest({"POST", "/admin/drain", "", "{\"timeoutMs\":3000,\"target\":\"127.0.0.1:41000\"}"});
    EXPECT_EQ(drainResp.statusCode, 200u);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Draining);
    EXPECT_EQ(control.HandleRequest({"GET", "/readyz", "", ""}).statusCode, 503u);

    pair.Pump(6);
    EXPECT_TRUE(redirected);
    EXPECT_EQ(redirectTarget, NetworkAddress::Parse("127.0.0.1:41000"));
}

TEST(NetworkControlTest, HttpWireParseAndFormatRoundTrip)
{
    const std::string raw = "POST /admin/redirect?target=127.0.0.1:7778 HTTP/1.1\r\nHost: localhost\r\n\r\n{\"session\":9}";
    ControlHttpRequest req;
    ASSERT_TRUE(ControlPlaneService::ParseHttpRequest(raw, req));
    EXPECT_EQ(req.method, "POST");
    EXPECT_EQ(req.path, "/admin/redirect");
    EXPECT_EQ(req.query, "target=127.0.0.1:7778");
    EXPECT_EQ(req.body, "{\"session\":9}");

    const std::string wire = ControlPlaneService::FormatHttpResponse(
        ControlHttpResponse{200, "OK", "application/json", "{\"ok\":true}"});
    EXPECT_NE(wire.find("HTTP/1.1 200 OK\r\n"), std::string::npos);
    EXPECT_NE(wire.find("Content-Length: 11\r\n"), std::string::npos);
    EXPECT_NE(wire.find("{\"ok\":true}"), std::string::npos);
}

TEST(NetworkControlTest, AdminBearerAuthTimeoutClampAndTruncatedHttpRejection)
{
    uint64_t nowMs = 1000;
    NetPair pair;
    pair.ConnectAndSettle();
    pair.server->SetClock([&]() { return nowMs; });

    ControlPlaneService control(*pair.server, 500);
    control.SetAdminBearerToken("secret-ops-token");

    // Truncated HTTP request without header terminator must be rejected.
    ControlHttpRequest parsed;
    EXPECT_FALSE(ControlPlaneService::ParseHttpRequest("GET /healthz HTTP/1.1\r\nHost: localhost\r\n", parsed));

    // Authorization header is extracted case-insensitively.
    ASSERT_TRUE(ControlPlaneService::ParseHttpRequest(
        "POST /admin/drain HTTP/1.1\r\nauthorization: Bearer secret-ops-token\r\n\r\n{\"timeoutMs\":4294967296}",
        parsed));
    EXPECT_EQ(parsed.authorization, "Bearer secret-ops-token");

    // Missing or wrong Bearer token returns 401 and does not drain.
    EXPECT_EQ(control.HandleRequest({"POST", "/admin/drain", "", "{\"timeoutMs\":1000}", ""}).statusCode, 401u);
    EXPECT_EQ(control.HandleRequest({"POST", "/admin/drain", "", "{\"timeoutMs\":1000}", "Bearer wrong"}).statusCode,
              401u);
    EXPECT_EQ(control.HandleRequest({"POST", "/admin/redirect", "", "{\"target\":\"127.0.0.1:9999\"}", ""}).statusCode,
              401u);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Accepting);

    // Valid Bearer token succeeds; >UINT32_MAX timeoutMs clamps to UINT32_MAX (not truncated to 0).
    EXPECT_EQ(control.HandleRequest(parsed).statusCode, 200u);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Draining);
    // Advance by 5s: must still be Draining (not immediately closed or zero-timeout).
    nowMs = 6000;
    pair.server->Update();
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Draining);
}
