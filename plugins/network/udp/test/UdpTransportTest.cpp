//
// Created on 2026/09/25.
//

#include <network/TransportRegistry.h>
#include <network/udp/UdpTransport.h>

#include "Conformance.h"

#include <gtest/gtest.h>

using namespace sky::net;
using namespace sky::net::test;

TEST(UdpTransportTest, ConformanceOverUdp)
{
    RunTransportConformance(
        []() -> TransportPtr { return MakeTransportPtr<UdpTransport>(); },
        []() -> TransportPtr { return MakeTransportPtr<UdpTransport>(); },
        "127.0.0.1:0");
}

TEST(UdpTransportTest, ConformanceOverUdpIpv6Loopback)
{
    RunTransportConformance(
        []() -> TransportPtr { return MakeTransportPtr<UdpTransport>(); },
        []() -> TransportPtr { return MakeTransportPtr<UdpTransport>(); },
        "[::1]:0");
}

TEST(UdpTransportTest, FactoryRegistrationAndHeartbeatKeepAliveOverUdp)
{
    RegisterUdpTransportFactories();
    auto &registry = TransportRegistry::Get();
    EXPECT_TRUE(registry.Has("udp"));
    EXPECT_TRUE(registry.Has("enet"));

    TransportPtr serverBackend  = registry.Create("udp");
    TransportPtr clientBackendA = registry.Create("udp");
    TransportPtr clientBackendB = registry.Create("enet");
    ASSERT_TRUE(serverBackend != nullptr);
    ASSERT_TRUE(clientBackendA != nullptr);
    ASSERT_TRUE(clientBackendB != nullptr);

    NetworkHostConfig serverConfig;
    serverConfig.role                = NetworkRole::Server;
    serverConfig.heartbeatIntervalMs = 20;
    serverConfig.timeoutMs           = 150;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    ASSERT_TRUE(server.AttachTransport(NetworkRole::Server, serverBackend.get()));
    NetworkAddress boundAddr;
    ASSERT_TRUE(server.Listen(NetworkAddress::Parse("127.0.0.1:0"), 2, &boundAddr));
    ASSERT_TRUE(boundAddr.IsValid());

    NetworkHostConfig clientConfig;
    clientConfig.role                = NetworkRole::Client;
    clientConfig.heartbeatIntervalMs = 20;
    clientConfig.timeoutMs           = 150;
    NetworkHost clientA(clientConfig);
    NetworkHost clientB(clientConfig);
    ASSERT_TRUE(clientA.AttachTransport(NetworkRole::Client, clientBackendA.get()));
    ASSERT_TRUE(clientB.AttachTransport(NetworkRole::Client, clientBackendB.get()));

    int serverDisconnected = 0;
    server.AddDisconnectObserver([&](ConnectionId, DisconnectReason) { ++serverDisconnected; });

    clientA.Connect(boundAddr);
    clientB.Connect(boundAddr);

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

    clientA.Stop();
    clientB.Stop();
    server.Stop();
    serverBackend->Shutdown();
    serverBackend->Shutdown(); // idempotent refcount check
    UnregisterUdpTransportFactories();
}
