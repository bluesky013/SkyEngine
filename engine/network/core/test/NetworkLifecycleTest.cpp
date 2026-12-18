//
// Created on 2026/09/25.
//

#include <network/NetworkHost.h>

#include "Harness.h"

#include <gtest/gtest.h>
#include <string>

using namespace sky::net;
using namespace sky::net::test;

TEST(NetworkLifecycleTest, InitialStateIsAccepting)
{
    NetPair pair;
    pair.ConnectAndSettle();
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Accepting);
}

TEST(NetworkLifecycleTest, DrainRejectsNewConnections)
{
    NetPair pair;
    pair.ConnectAndSettle();
    ASSERT_EQ(pair.serverConnected, 1);

    pair.server->DrainToClosed();
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Draining);

    // A second client connects while the server is draining.
    TransportConfig secondTransportCfg;
    secondTransportCfg.hub = &pair.hub;
    LoopbackTransport secondBackend(secondTransportCfg);
    ASSERT_TRUE(secondBackend.Init());
    NetworkHostConfig secondConfig;
    secondConfig.role = NetworkRole::Client;
    NetworkHost second(secondConfig);
    second.AttachTransport(NetworkRole::Client, &secondBackend);
    int              secondDisconnected = 0;
    DisconnectReason secondReason       = DisconnectReason::Unknown;
    second.SetDisconnectHandler([&](ConnectionId, DisconnectReason reason) {
        ++secondDisconnected;
        secondReason = reason;
    });
    second.Connect(NetworkAddress::Parse(LOOPBACK_ADDR));

    for (int i = 0; i < 20; ++i) {
        second.Update();
        pair.server->Update();
    }

    EXPECT_EQ(pair.serverConnected, 1);
    EXPECT_EQ(secondDisconnected, 1);
    EXPECT_EQ(secondReason, DisconnectReason::ServerShutdown);
}

TEST(NetworkLifecycleTest, DrainTransitionsToClosedWhenLastClientDisconnects)
{
    NetPair pair;
    pair.ConnectAndSettle();

    std::vector<NetworkLifecycle> transitions;
    pair.server->AddLifecycleObserver([&](NetworkLifecycle state) { transitions.push_back(state); });

    pair.server->DrainToClosed();
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Draining);

    pair.client->Disconnect(pair.clientConn, DisconnectReason::LocalClose);
    pair.Pump(10);

    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Closed);
    ASSERT_EQ(transitions.size(), 2u);
    EXPECT_EQ(transitions[0], NetworkLifecycle::Draining);
    EXPECT_EQ(transitions[1], NetworkLifecycle::Closed);
}

TEST(NetworkLifecycleTest, DrainTransitionsToClosedOnTimeout)
{
    uint64_t nowMs = 1000;
    NetPair  pair;
    pair.ConnectAndSettle();
    pair.server->SetClock([&]() { return nowMs; });

    int clientDisconnected = 0;
    pair.client->AddDisconnectObserver([&](ConnectionId, DisconnectReason) { ++clientDisconnected; });

    pair.server->DrainToClosed(500);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Draining);

    nowMs = 1499;
    pair.Pump(2);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Draining);

    nowMs = 1500;
    pair.Pump(6);
    EXPECT_EQ(pair.server->GetLifecycleState(), NetworkLifecycle::Closed);
    EXPECT_EQ(clientDisconnected, 1);
}

TEST(NetworkLifecycleTest, RedirectMovesClient)
{
    NetPair pair;
    pair.ConnectAndSettle();
    ASSERT_EQ(pair.serverConnected, 1);

    NetworkAddress target     = NetworkAddress::Parse("loopback:7000");
    bool           redirected = false;
    NetworkAddress received;
    pair.client->SetRedirectHandler([&](const NetworkAddress &address, SessionId, const ResumeToken &) {
        redirected = true;
        received   = address;
    });

    EXPECT_EQ(pair.server->RedirectTo(pair.serverConn, target), NetResult::Ok);
    pair.Pump(4);

    EXPECT_TRUE(redirected);
    EXPECT_EQ(received, target);
}

TEST(NetworkLifecycleTest, StopClosesHost)
{
    NetPair pair;
    pair.ConnectAndSettle();

    pair.client->Stop();
    EXPECT_EQ(pair.client->GetLifecycleState(), NetworkLifecycle::Closed);

    // Updating a stopped caller-pump host must be safe.
    pair.client->Update();
}
