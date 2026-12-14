//
// Created on 2026/12/13.
//

#include <network/gns/GnsBackend.h>

#include "Conformance.h"

#include <chrono>
#include <gtest/gtest.h>
#include <memory>
#include <thread>

using namespace sky::net;
using namespace sky::net::test;

TEST(GnsNetworkTest, ConformanceOverEncryptedUdpIpv4)
{
    RunBackendConformance(
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<GnsBackend>(); },
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<GnsBackend>(); },
        "127.0.0.1:39801");
}

TEST(GnsNetworkTest, ConformanceOverEncryptedUdpIpv6)
{
    RunBackendConformance(
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<GnsBackend>(); },
        []() -> std::unique_ptr<INetBackend> { return std::make_unique<GnsBackend>(); },
        "[::1]:39802");
}

TEST(GnsNetworkTest, RequireEncryptionGateAndLiveEncryptionVerification)
{
    GnsBackend serverBackend;
    GnsBackend clientBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());
    EXPECT_TRUE(serverBackend.GetCaps().encryption);
    EXPECT_TRUE(serverBackend.GetCaps().realSendSequence);

    NetworkHostConfig serverConfig;
    serverConfig.role              = NetworkRole::Server;
    serverConfig.requireEncryption = true;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    server.SetTokenCodec(ResumeTokenCodec(0x474E5332303236ull));
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_TRUE(server.Start());
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:39803"), 4), nullptr);

    NetworkHostConfig clientConfig;
    clientConfig.role              = NetworkRole::Client;
    clientConfig.requireEncryption = true;
    NetworkHost client(clientConfig);
    ASSERT_TRUE(client.AttachBackend(NetworkRole::Client, &clientBackend));
    ASSERT_TRUE(client.Start());

    ConnectionId serverConn = INVALID_CONNECTION_ID;
    ConnectionId clientConn = INVALID_CONNECTION_ID;
    SessionId    session    = INVALID_SESSION_ID;
    server.AddConnectObserver([&](ConnectionId id) { serverConn = id; });
    client.AddConnectObserver([&](ConnectionId id) { clientConn = id; });
    client.AddSessionObserver([&](ConnectionId, SessionId sid) { session = sid; });

    MessageSequence lastSeq = 0;
    server.RegisterChannelHandler(
        6, [&](ConnectionId, ChannelId, MessageSequence seq, std::span<const uint8_t>) { lastSeq = seq; });

    client.Connect(NetworkAddress::Parse("127.0.0.1:39803"));
    ASSERT_TRUE(PumpUntil(client, server, [&]() {
        return IsValid(serverConn) && IsValid(clientConn) && IsValid(session);
    }));

    // Verify GNS reports active AES-GCM encryption on both ends.
    EXPECT_TRUE(serverBackend.IsConnectionEncrypted(serverConn));
    EXPECT_TRUE(clientBackend.IsConnectionEncrypted(clientConn));

    const uint8_t payload[] = {'g', 'n', 's', '!'};
    EXPECT_EQ(client.Send(clientConn, 6, payload, DeliveryMode::UnreliableSequenced), NetResult::Ok);
    ASSERT_TRUE(PumpUntil(client, server, [&]() { return lastSeq > 0u; }, 2000));
    EXPECT_GT(lastSeq, 0u);

    client.Stop();
    server.Stop();
}

TEST(GnsNetworkTest, EnforcesMaxConnectionsAndHeartbeatKeepAlive)
{
    GnsBackend serverBackend;
    GnsBackend clientBackendA;
    GnsBackend clientBackendB;
    GnsBackend clientBackendC;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackendA.Init());
    ASSERT_TRUE(clientBackendB.Init());
    ASSERT_TRUE(clientBackendC.Init());

    NetworkHostConfig serverConfig;
    serverConfig.role                = NetworkRole::Server;
    serverConfig.requireEncryption   = true;
    serverConfig.heartbeatIntervalMs = 25;
    serverConfig.timeoutMs           = 200;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_TRUE(server.Start());
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:39804"), 2), nullptr);

    NetworkHostConfig clientConfig;
    clientConfig.role                = NetworkRole::Client;
    clientConfig.requireEncryption   = true;
    clientConfig.heartbeatIntervalMs = 25;
    clientConfig.timeoutMs           = 200;
    NetworkHost clientA(clientConfig);
    NetworkHost clientB(clientConfig);
    NetworkHost clientC(clientConfig);
    ASSERT_TRUE(clientA.AttachBackend(NetworkRole::Client, &clientBackendA));
    ASSERT_TRUE(clientB.AttachBackend(NetworkRole::Client, &clientBackendB));
    ASSERT_TRUE(clientC.AttachBackend(NetworkRole::Client, &clientBackendC));
    ASSERT_TRUE(clientA.Start());
    ASSERT_TRUE(clientB.Start());
    ASSERT_TRUE(clientC.Start());

    clientA.Connect(NetworkAddress::Parse("127.0.0.1:39804"));
    clientB.Connect(NetworkAddress::Parse("127.0.0.1:39804"));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        server.Update();
        clientA.Update();
        clientB.Update();
        if (server.GetStats().activeConnections == 2u) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_EQ(server.GetStats().activeConnections, 2u);

    // A third connection must be rejected by maxConnections = 2 while A & B stay alive via heartbeats.
    clientC.Connect(NetworkAddress::Parse("127.0.0.1:39804"));
    const auto holdEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < holdEnd) {
        server.Update();
        clientA.Update();
        clientB.Update();
        clientC.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(server.GetStats().activeConnections, 2u);
    EXPECT_EQ(server.GetStats().protocolErrors, 0u);

    clientC.Stop();
    clientB.Stop();
    clientA.Stop();
    server.Stop();
}

TEST(GnsNetworkTest, OwnedThreadConcurrentSendByIdAndDisconnectIsRaceFree)
{
    GnsBackend serverBackend;
    GnsBackend clientBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig srvCfg;
    srvCfg.role              = NetworkRole::Server;
    srvCfg.requireEncryption = true;
    NetworkHost server(srvCfg);
    server.SetServer(true);
    server.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:39809"), 8), nullptr);
    ASSERT_TRUE(server.Start());

    ConnectionId serverConn = INVALID_CONNECTION_ID;
    server.AddConnectObserver([&](ConnectionId id) { serverConn = id; });

    NetworkHostConfig cliCfg;
    cliCfg.role              = NetworkRole::Client;
    cliCfg.requireEncryption = true;
    NetworkHost client(cliCfg);
    client.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(client.AttachBackend(NetworkRole::Client, &clientBackend));
    ASSERT_TRUE(client.Start());
    ConnectionId clientConn = client.Connect(NetworkAddress::Parse("127.0.0.1:39809"));
    ASSERT_TRUE(IsValid(clientConn));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline && !IsValid(serverConn)) {
        server.Update();
        client.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(IsValid(serverConn));

    // Hammer SendById & GetStats from main thread while peer disconnects on OwnedThread I/O worker.
    const std::vector<uint8_t> payload(64, 0x7Au);
    client.Disconnect(clientConn, DisconnectReason::LocalClose);
    for (int i = 0; i < 60; ++i) {
        (void)server.Send(serverConn, 6, payload, DeliveryMode::Unreliable);
        (void)server.GetStats();
        server.Update();
        client.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    client.Stop();
    server.Stop();
    clientBackend.Shutdown();
    serverBackend.Shutdown();
}
