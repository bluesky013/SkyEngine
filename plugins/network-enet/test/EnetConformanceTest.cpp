//
// Created on 2026/09/25.
//

#include <network/enet/EnetBackend.h>

#include "Conformance.h"

#include <gtest/gtest.h>
#include <memory>

using namespace sky::net;
using namespace sky::net::test;

TEST(EnetNetworkTest, ConformanceOverUdp)
{
    RunBackendConformance(
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<EnetBackend>(); },
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<EnetBackend>(); },
        "127.0.0.1:39555");
}

TEST(EnetNetworkTest, ConformanceOverUdpIpv6Loopback)
{
    RunBackendConformance(
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<EnetBackend>(); },
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<EnetBackend>(); },
        "[::1]:39556");
}

TEST(EnetNetworkTest, HeartbeatKeepAliveAndConfiguredMaxConnectionsOverUdp)
{
    EnetBackend serverBackend;
    EnetBackend clientBackendA;
    EnetBackend clientBackendB;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackendA.Init());
    ASSERT_TRUE(clientBackendB.Init());

    NetworkHostConfig serverConfig;
    serverConfig.role                = NetworkRole::Server;
    serverConfig.heartbeatIntervalMs = 20;
    serverConfig.timeoutMs           = 150;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:39557"), 2), nullptr);

    NetworkHostConfig clientConfig;
    clientConfig.role                = NetworkRole::Client;
    clientConfig.heartbeatIntervalMs = 20;
    clientConfig.timeoutMs           = 150;
    NetworkHost clientA(clientConfig);
    NetworkHost clientB(clientConfig);
    ASSERT_TRUE(clientA.AttachBackend(NetworkRole::Client, &clientBackendA));
    ASSERT_TRUE(clientB.AttachBackend(NetworkRole::Client, &clientBackendB));

    int serverDisconnected = 0;
    server.AddDisconnectObserver([&](ConnectionId, DisconnectReason) { ++serverDisconnected; });

    clientA.Connect(NetworkAddress::Parse("127.0.0.1:39557"));
    clientB.Connect(NetworkAddress::Parse("127.0.0.1:39557"));

    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < connectDeadline) {
        server.Update();
        clientA.Update();
        clientB.Update();
        if (server.GetStats().activeConnections == 2u) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(server.GetStats().activeConnections, 2u);

    // Run beyond timeoutMs with no user payloads; heartbeats over logical control channel keep peers alive.
    const auto keepAliveEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(220);
    while (std::chrono::steady_clock::now() < keepAliveEnd) {
        server.Update();
        clientA.Update();
        clientB.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(server.GetStats().activeConnections, 2u);
    EXPECT_EQ(serverDisconnected, 0);
    EXPECT_EQ(server.GetStats().protocolErrors, 0u);
    EXPECT_EQ(clientA.GetStats().protocolErrors, 0u);
}
