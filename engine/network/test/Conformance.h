//
// Created on 2026/09/25.
//

#pragma once

#include <network/NetworkHost.h>

#include "LoopbackHarness.h"

#include <chrono>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace sky::net::test {

    // Pumps both hosts until the predicate holds or the deadline passes. Uses small sleeps so real
    // socket backends (ENet) get time to complete handshakes and deliveries.
    inline bool PumpUntil(NetworkHost &client, NetworkHost &server, const std::function<bool()> &done,
                          int timeoutMs = 3000)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            client.Update();
            server.Update();
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    }

    // Shared conformance suite every backend must pass. The factories create fresh backends; the suite
    // wires them through NetworkHost, connects, exercises each advertised delivery mode, and closes.
    inline void RunBackendConformance(const std::function<std::unique_ptr<INetBackend>()> &serverFactory,
                                      const std::function<std::unique_ptr<INetBackend>()> &clientFactory,
                                      const char *address)
    {
        auto serverBackend = serverFactory();
        auto clientBackend = clientFactory();
        ASSERT_TRUE(serverBackend != nullptr);
        ASSERT_TRUE(clientBackend != nullptr);
        ASSERT_TRUE(serverBackend->Init());
        ASSERT_TRUE(clientBackend->Init());

        NetworkHost server(ServerHostConfig());
        server.SetServer(true);
        server.SetTokenCodec(ResumeTokenCodec(0x51A7E2026ull));
        ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, serverBackend.get()));
        ASSERT_NE(server.Listen(NetworkAddress::Parse(address)), nullptr);

        NetworkHost client(ClientHostConfig());
        ASSERT_TRUE(client.AttachBackend(NetworkRole::Client, clientBackend.get()));

        int serverConnected = 0;
        ConnectionId serverConn = INVALID_CONNECTION_ID;
        server.SetConnectHandler([&](ConnectionId id) {
            ++serverConnected;
            serverConn = id;
        });
        int clientConnected = 0;
        ConnectionId clientConn = INVALID_CONNECTION_ID;
        client.SetConnectHandler([&](ConnectionId id) {
            ++clientConnected;
            clientConn = id;
        });

        SessionId clientSession = INVALID_SESSION_ID;
        client.AddSessionObserver([&](ConnectionId, SessionId session) { clientSession = session; });

        std::vector<std::string> received;
        server.SetMessageHandler([&](ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t> payload) {
            received.emplace_back(reinterpret_cast<const char *>(payload.data()), payload.size());
        });
        int serverDisconnected = 0;
        server.SetDisconnectHandler([&](ConnectionId, DisconnectReason) { ++serverDisconnected; });

        client.Connect(NetworkAddress::Parse(address));
        ASSERT_TRUE(PumpUntil(client, server, [&]() {
            return serverConnected == 1 && clientConnected == 1 && IsValid(clientSession);
        }));
        ASSERT_EQ(serverConnected, 1);
        ASSERT_EQ(clientConnected, 1);

        // Session handshake (Hello/HelloAck) completed over the backend.
        EXPECT_TRUE(IsValid(clientSession));
        EXPECT_EQ(server.GetSession(serverConn), clientSession);
        EXPECT_FALSE(client.GetResumeToken().IsZero());

        // Mismatched generation handle must not resolve to the live connection.
        const ConnectionId staleHandle{serverConn.index, serverConn.generation + 1};
        EXPECT_EQ(serverBackend->GetConnection(staleHandle), nullptr);
        EXPECT_NE(serverBackend->GetConnection(serverConn), nullptr);

        auto send = [&](DeliveryMode mode, const std::string &text) {
            return client.Send(clientConn, 1,
                               std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(text.data()), text.size()),
                               mode);
        };

        // Reliable ordered, in order.
        received.clear();
        EXPECT_EQ(send(DeliveryMode::ReliableOrdered, "r0"), NetResult::Ok);
        EXPECT_EQ(send(DeliveryMode::ReliableOrdered, "r1"), NetResult::Ok);
        ASSERT_TRUE(PumpUntil(client, server, [&]() { return received.size() >= 2; }, 2000));
        ASSERT_EQ(received.size(), 2u);
        EXPECT_EQ(received[0], "r0");
        EXPECT_EQ(received[1], "r1");

        // Each advertised delivery mode delivers.
        const auto &caps = serverBackend->GetCaps();
        if (caps.Supports(DeliveryMode::Unreliable)) {
            received.clear();
            EXPECT_EQ(send(DeliveryMode::Unreliable, "u0"), NetResult::Ok);
            ASSERT_TRUE(PumpUntil(client, server, [&]() { return !received.empty(); }, 2000));
        }
        if (caps.Supports(DeliveryMode::UnreliableSequenced)) {
            received.clear();
            EXPECT_EQ(send(DeliveryMode::UnreliableSequenced, "s0"), NetResult::Ok);
            ASSERT_TRUE(PumpUntil(client, server, [&]() { return !received.empty(); }, 2000));
        }

        // Unsupported mode is rejected rather than downgraded.
        if (!caps.Supports(DeliveryMode::Unreliable)) {
            EXPECT_EQ(send(DeliveryMode::Unreliable, "x"), NetResult::UnsupportedDeliveryMode);
        }

        // Redirect delivers target address + verifiable resume token and closes the connection.
        const NetworkAddress redirectTarget = NetworkAddress::Parse("127.0.0.1:40001");
        bool redirected = false;
        NetworkAddress receivedTarget;
        SessionId redirectSession = INVALID_SESSION_ID;
        ResumeToken redirectToken;
        client.AddRedirectObserver([&](const NetworkAddress &target, SessionId session, const ResumeToken &token) {
            redirected      = true;
            receivedTarget  = target;
            redirectSession = session;
            redirectToken   = token;
        });
        ASSERT_EQ(server.RedirectTo(serverConn, redirectTarget), NetResult::Ok);
        ASSERT_TRUE(PumpUntil(client, server, [&]() { return redirected && serverDisconnected == 1; }, 2000));
        EXPECT_TRUE(redirected);
        EXPECT_EQ(receivedTarget, redirectTarget);
        EXPECT_EQ(redirectSession, clientSession);
        EXPECT_FALSE(redirectToken.IsZero());
        EXPECT_EQ(server.GetStats().protocolErrors, 0u);
        EXPECT_EQ(client.GetStats().protocolErrors, 0u);
    }

} // namespace sky::net::test
