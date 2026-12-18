//
// Created on 2026/12/13.
//

#include <dedicated_server/control/ControlPlaneService.h>
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
#include <dedicated_server/control/AsioControlServer.h>
#endif

#include "Harness.h"

#include <atomic>
#include <gtest/gtest.h>
#include <thread>

using namespace sky::net;
using namespace sky::net::test;

TEST(ControlPlaneTest, HealthFailsClosedUntilFirstTickAndAdminRequiresBearerToken)
{
    uint64_t nowMs = 1000;
    NetPair  pair;
    pair.ConnectAndSettle();
    pair.server->SetClock([&]() { return nowMs; });

    ControlPlaneService control(*pair.server, 500);

    // Before first NotifyTick, /healthz MUST fail closed (503).
    EXPECT_EQ(control.HandleRequest({"GET", "/healthz", "", ""}).statusCode, 503u);

    // Without adminBearerToken configured, /admin/* MUST fail closed with 403 Forbidden.
    EXPECT_EQ(control.HandleRequest({"POST", "/admin/drain", "", "{\"timeoutMs\":1000}"}).statusCode, 403u);
    EXPECT_EQ(control.HandleRequest({"POST", "/admin/redirect", "", "{\"target\":\"127.0.0.1:9999\"}"}).statusCode, 403u);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Accepting);

    control.SetAdminBearerToken("ops-secret");
    control.NotifyTick(nowMs);
    control.UpdateAppMetrics(ControlAppMetrics{1.75, 42u});

    EXPECT_EQ(control.HandleRequest({"GET", "/healthz", "", ""}).statusCode, 200u);
    EXPECT_EQ(control.HandleRequest({"GET", "/readyz", "", ""}).statusCode, 200u);

    const ControlHttpResponse metrics = control.HandleRequest({"GET", "/metrics", "", ""});
    EXPECT_EQ(metrics.statusCode, 200u);
    EXPECT_NE(metrics.body.find("sky_net_active_connections 1"), std::string::npos);
    EXPECT_NE(metrics.body.find("sky_repl_entities 42"), std::string::npos);

    // Stalled main loop flips /healthz to 503.
    nowMs = 2000;
    EXPECT_EQ(control.HandleRequest({"GET", "/healthz", "", ""}).statusCode, 503u);
    control.NotifyTick(nowMs);
    EXPECT_EQ(control.HandleRequest({"GET", "/healthz", "", ""}).statusCode, 200u);

    // Invalid parameters must return 400 WITHOUT mutating lifecycle or redirecting all clients!
    EXPECT_EQ(control.HandleRequest({"POST", "/admin/drain", "", "{\"target\":\"not-an-addr\"}", "Bearer ops-secret"})
                  .statusCode,
              400u);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Accepting);
    EXPECT_EQ(
        control.HandleRequest({"POST", "/admin/redirect", "", "{\"target\":\"127.0.0.1:41000\",\"session\":\"abc\"}",
                               "Bearer ops-secret"})
            .statusCode,
        400u);
    EXPECT_EQ(pair.server->GetStats().activeConnections, 1u);

    // Valid admin drain + redirect transitions Draining -> Closed once all clients are redirected.
    bool           sawDraining = false;
    bool           redirected  = false;
    NetworkAddress redirectTarget;
    pair.server->AddLifecycleObserver([&](NetworkLifecycle state) {
        if (state == NetworkLifecycle::Draining) {
            sawDraining = true;
        }
    });
    pair.client->AddRedirectObserver([&](const NetworkAddress &addr, SessionId, const ResumeToken &) {
        redirected     = true;
        redirectTarget = addr;
    });

    const ControlHttpResponse drainResp = control.HandleRequest(
        {"POST", "/admin/drain", "", "{\"timeoutMs\":3000,\"target\":\"127.0.0.1:41000\"}", "Bearer ops-secret"});
    EXPECT_EQ(drainResp.statusCode, 200u);
    EXPECT_TRUE(sawDraining);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Closed);
    EXPECT_EQ(control.HandleRequest({"GET", "/readyz", "", ""}).statusCode, 503u);

    pair.Pump(6);
    EXPECT_TRUE(redirected);
    EXPECT_EQ(redirectTarget, NetworkAddress::Parse("127.0.0.1:41000"));
}

TEST(ControlPlaneTest, HttpWireParseFormatBearerAuthAndDeferredCommands)
{
    const std::string  raw = "POST /admin/redirect?target=127.0.0.1:7778 HTTP/1.1\r\nHost: localhost\r\n\r\n{\"session\":9}";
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

    uint64_t nowMs = 1000;
    NetPair  pair;
    pair.ConnectAndSettle();
    pair.server->SetClock([&]() { return nowMs; });

    ControlPlaneService control(*pair.server, 500);
    control.SetAdminBearerToken("secret-ops-token");
    control.SetDeferAdminCommands(true);

    ControlHttpRequest parsed;
    EXPECT_FALSE(ControlPlaneService::ParseHttpRequest("GET /healthz HTTP/1.1\r\nHost: localhost\r\n", parsed));

    ASSERT_TRUE(ControlPlaneService::ParseHttpRequest(
        "POST /admin/drain HTTP/1.1\r\nauthorization: Bearer secret-ops-token\r\n\r\n{\"timeoutMs\":4294967296}",
        parsed));
    EXPECT_EQ(parsed.authorization, "Bearer secret-ops-token");

    EXPECT_EQ(control.HandleRequest({"POST", "/admin/drain", "", "{\"timeoutMs\":1000}", ""}).statusCode, 401u);
    EXPECT_EQ(control.HandleRequest({"POST", "/admin/drain", "", "{\"timeoutMs\":1000}", "Bearer wrong"}).statusCode,
              401u);

    // Deferred mode queues drain command until DrainPendingCommands() runs on game thread.
    EXPECT_EQ(control.HandleRequest(parsed).statusCode, 202u);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Accepting);
    EXPECT_EQ(control.DrainPendingCommands(), 1u);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Draining);

    // Clamped >UINT32_MAX timeout must not immediately close after 5s.
    nowMs = 6000;
    pair.server->Update();
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Draining);
}

#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
TEST(ControlPlaneTest, LiveAsioControlServerEnforcesBearerAuthAndProbes)
{
    NetworkHostConfig cfg;
    cfg.role = NetworkRole::Server;
    NetworkHost host(cfg);
    host.SetServer(true);

    ControlPlaneService service(host, 5000);
    service.SetAdminBearerToken("live-admin-secret");
    service.SetDeferAdminCommands(true);
    service.NotifyTick(host.Now());
    service.UpdateAppMetrics(ControlAppMetrics{0.85, 12u});

    AsioControlServer controlServer(service);
    ASSERT_TRUE(controlServer.Start(NetworkAddress::Parse("127.0.0.1:0")));
    const NetworkAddress addr = controlServer.GetBoundAddress();
    ASSERT_TRUE(addr.IsValid());

    std::atomic<bool> stopPolling{false};
    std::thread       pollThread([&]() {
        while (!stopPolling.load()) {
            controlServer.Poll(5);
        }
    });

    ControlHttpResponse resp;
    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"GET", "/healthz", "", ""}, resp));
    EXPECT_EQ(resp.statusCode, 200u);

    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"GET", "/readyz", "", ""}, resp));
    EXPECT_EQ(resp.statusCode, 200u);

    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"GET", "/metrics", "", ""}, resp));
    EXPECT_EQ(resp.statusCode, 200u);
    EXPECT_NE(resp.body.find("sky_repl_entities 12"), std::string::npos);

    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"POST", "/admin/drain", "", "{\"timeoutMs\":1000}", ""}, resp));
    EXPECT_EQ(resp.statusCode, 401u);

    ASSERT_TRUE(AsioControlServer::SendHttpRequest(
        addr, {"POST", "/admin/drain", "", "{\"timeoutMs\":1000}", "Bearer live-admin-secret"}, resp));
    EXPECT_EQ(resp.statusCode, 202u);
    EXPECT_EQ(service.DrainPendingCommands(), 1u);

    ASSERT_TRUE(AsioControlServer::SendHttpRequest(addr, {"GET", "/readyz", "", ""}, resp));
    EXPECT_EQ(resp.statusCode, 503u);

    stopPolling.store(true);
    pollThread.join();
    controlServer.Stop();
}
#endif
