//
// Created on 2026/12/13.
//

#include <network/cluster/ClusterNode.h>

#include "Harness.h"

#include <gtest/gtest.h>

using namespace sky::net;
using namespace sky::net::test;

TEST(NetworkClusterTest, RequestResponseTimeoutAndEnumBounds)
{
    uint64_t nowMs = 1000;
    NetPair pair;
    pair.ConnectAndSettle();
    pair.client->SetClock([&]() { return nowMs; });
    pair.server->SetClock([&]() { return nowMs; });

    ClusterNode serverCluster(*pair.server);
    ClusterNode clientCluster(*pair.client);

    serverCluster.RegisterRequestHandler(
        static_cast<uint16_t>(ClusterMessageType::ValidateTicket),
        [](ConnectionId, std::span<const uint8_t> req, std::vector<uint8_t> &resp) {
            resp.assign(req.begin(), req.end());
            resp.push_back(0x01);
            return ClusterStatus::Ok;
        });

    ClusterStatus replyStatus = ClusterStatus::Rejected;
    std::vector<uint8_t> replyBytes;
    const uint8_t ticket[2] = {0xAA, 0xBB};
    ASSERT_NE(clientCluster.SendRequest(
                  pair.clientConn, static_cast<uint16_t>(ClusterMessageType::ValidateTicket), ticket, 500,
                  [&](ClusterStatus status, std::span<const uint8_t> payload) {
                      replyStatus = status;
                      replyBytes.assign(payload.begin(), payload.end());
                  }),
              0u);

    pair.Pump(6);
    EXPECT_EQ(replyStatus, ClusterStatus::Ok);
    ASSERT_EQ(replyBytes.size(), 3u);
    EXPECT_EQ(replyBytes[0], 0xAA);
    EXPECT_EQ(replyBytes[2], 0x01);

    // Timeout path when no response arrives.
    ClusterStatus timeoutStatus = ClusterStatus::Ok;
    clientCluster.SendRequest(pair.clientConn, static_cast<uint16_t>(ClusterMessageType::MatchResult), ticket, 200,
                              [&](ClusterStatus status, std::span<const uint8_t>) { timeoutStatus = status; });
    nowMs = 1250;
    clientCluster.Update();
    EXPECT_EQ(timeoutStatus, ClusterStatus::Timeout);

    // Enum bounds check on ClusterFrameCodec::Decode preserves valid output on failure.
    const uint8_t invalidKind[17] = {1, static_cast<uint8_t>(ClusterFrameKind::Count), 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
                                     0, 0, 0, 0};
    ClusterFrame preserved;
    preserved.kind = ClusterFrameKind::Event;
    EXPECT_FALSE(ClusterFrameCodec::Decode(invalidKind, preserved));
    EXPECT_EQ(preserved.kind, ClusterFrameKind::Event);
}

TEST(NetworkClusterTest, KeyRingPushAndSessionRevokeSyncToGameHost)
{
    NetPair pair;
    pair.ConnectAndSettle();

    ClusterNode serverCluster(*pair.server);
    ClusterNode clientCluster(*pair.client);

    // Game host receiving cluster pushes.
    NetworkHost gameHost(ServerHostConfig());
    clientCluster.BindKeyRingSync(gameHost);
    clientCluster.BindSessionRevocation(gameHost);

    ResumeKeyRing pushedRing;
    pushedRing.AddKey(7, ResumeKeyRing::DeriveKeyFromSeed(0xCAFEBABEull), 0, true);
    ASSERT_EQ(serverCluster.SendKeyRingPush(pair.serverConn, pushedRing), NetResult::Ok);
    ASSERT_EQ(serverCluster.SendSessionRevoke(pair.serverConn, SessionId{99}, 0), NetResult::Ok);

    pair.Pump(6);
    EXPECT_EQ(gameHost.GetKeyRing().ActiveKeyId(), 7u);
    EXPECT_TRUE(gameHost.IsSessionRevoked(SessionId{99}, gameHost.Now()));
}

TEST(NetworkClusterTest, CrossPeerSpoofedResponseAndMalformedSessionRevokeAreRejected)
{
    LoopbackBackend serverBackend;
    LoopbackBackend peerABackend;
    LoopbackBackend peerBBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(peerABackend.Init());
    ASSERT_TRUE(peerBBackend.Init());

    NetworkHost hub(ServerHostConfig());
    hub.SetServer(true);
    ASSERT_TRUE(hub.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_NE(hub.Listen(NetworkAddress::Parse("loopback:9911")), nullptr);

    std::vector<ConnectionId> serverConns;
    hub.AddConnectObserver([&](ConnectionId id) { serverConns.push_back(id); });

    NetworkHost peerA(ClientHostConfig());
    NetworkHost peerB(ClientHostConfig());
    ASSERT_TRUE(peerA.AttachBackend(NetworkRole::Client, &peerABackend));
    ASSERT_TRUE(peerB.AttachBackend(NetworkRole::Client, &peerBBackend));
    ConnectionId connA = peerA.Connect(NetworkAddress::Parse("loopback:9911"));
    ConnectionId connB = peerB.Connect(NetworkAddress::Parse("loopback:9911"));
    for (int i = 0; i < 12; ++i) {
        hub.Update();
        peerA.Update();
        peerB.Update();
    }
    ASSERT_EQ(serverConns.size(), 2u);
    (void)connA;

    ClusterNode hubCluster(hub);
    NetworkHost gameHost(ServerHostConfig());
    hubCluster.BindSessionRevocation(gameHost);

    // Hub sends a request to serverConns[0]; peerB (serverConns[1]) attempts to spoof the response for reqId.
    bool gotReply = false;
    const uint64_t reqId =
        hubCluster.SendRequest(serverConns[0], static_cast<uint16_t>(ClusterMessageType::ValidateTicket), {}, 5000,
                               [&](ClusterStatus, std::span<const uint8_t>) { gotReply = true; });
    ASSERT_NE(reqId, 0u);

    ClusterFrame spoof;
    spoof.kind      = ClusterFrameKind::Response;
    spoof.msgType   = static_cast<uint16_t>(ClusterMessageType::ValidateTicket);
    spoof.requestId = reqId;
    spoof.status    = ClusterStatus::Ok;
    std::vector<uint8_t> spoofWire;
    ClusterFrameCodec::Encode(spoof, spoofWire);
    ASSERT_EQ(peerB.Send(connB, CHANNEL_CLUSTER_RPC, spoofWire, DeliveryMode::ReliableOrdered), NetResult::Ok);

    // Trailing bytes on SessionRevoke must be rejected.
    std::vector<uint8_t> badRevoke(17, 0);
    badRevoke[0] = 55;
    ClusterFrame revokeFrame;
    revokeFrame.kind    = ClusterFrameKind::Event;
    revokeFrame.msgType = static_cast<uint16_t>(ClusterMessageType::SessionRevoke);
    revokeFrame.payload = badRevoke;
    std::vector<uint8_t> revokeWire;
    ClusterFrameCodec::Encode(revokeFrame, revokeWire);
    ASSERT_EQ(peerB.Send(connB, CHANNEL_CLUSTER_RPC, revokeWire, DeliveryMode::ReliableOrdered), NetResult::Ok);

    for (int i = 0; i < 10; ++i) {
        hub.Update();
        peerA.Update();
        peerB.Update();
    }
    EXPECT_FALSE(gotReply);
    EXPECT_EQ(hubCluster.PendingRequestCount(), 1u);
    EXPECT_FALSE(gameHost.IsSessionRevoked(SessionId{55}, gameHost.Now()));

    hubCluster.UnbindSessionRevocation();

    // ClusterFrameCodec::Decode must reject trailing garbage bytes.
    std::vector<uint8_t> validWire;
    ClusterFrameCodec::Encode(spoof, validWire);
    ClusterFrame parsed;
    EXPECT_TRUE(ClusterFrameCodec::Decode(validWire, parsed));
    validWire.push_back(0xEE);
    EXPECT_FALSE(ClusterFrameCodec::Decode(validWire, parsed));
}

TEST(ClusterNodeTest, EntityHandoverTransfersPacketAndAcksOverCluster)
{
    LoopbackBackend serverBackend;
    LoopbackBackend clientBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost server(srvCfg);
    server.SetServer(true);
    ASSERT_TRUE(server.AttachBackend(NetworkRole::Server, &serverBackend));
    ASSERT_TRUE(server.Start());
    ASSERT_NE(server.Listen(NetworkAddress::Parse("127.0.0.1:42030")), nullptr);

    NetworkHostConfig cliCfg;
    cliCfg.role = NetworkRole::Client;
    NetworkHost client(cliCfg);
    ASSERT_TRUE(client.AttachBackend(NetworkRole::Client, &clientBackend));
    ASSERT_TRUE(client.Start());

    ClusterNode srvCluster(server);
    ClusterNode cliCluster(client);

    EntityHandoverPacket received;
    srvCluster.BindEntityHandover([&](ConnectionId, const EntityHandoverPacket &pkt) -> ClusterStatus {
        received = pkt;
        return ClusterStatus::Ok;
    });

    ConnectionId cliConn = client.Connect(NetworkAddress::Parse("127.0.0.1:42030"));
    ASSERT_TRUE(IsValid(cliConn));
    for (int i = 0; i < 6; ++i) {
        server.Update();
        client.Update();
    }

    EntityHandoverPacket sent;
    sent.uuidWord0    = 0xAABBCCDDEEFF0011ull;
    sent.uuidWord1    = 0x1122334455667788ull;
    sent.archetypeTag = 42u;
    sent.ownerSession = SessionId{9001};
    sent.stateBlob    = {0xDE, 0xAD, 0xBE, 0xEF};

    ClusterStatus replyStatus = ClusterStatus::Timeout;
    bool          gotReply    = false;
    ASSERT_NE(cliCluster.SendEntityHandover(cliConn, sent, 2000,
                                            [&](ClusterStatus st, std::span<const uint8_t>) {
                                                replyStatus = st;
                                                gotReply    = true;
                                            }),
              0u);
    for (int i = 0; i < 6; ++i) {
        server.Update();
        client.Update();
        cliCluster.Update();
    }
    EXPECT_TRUE(gotReply);
    EXPECT_EQ(replyStatus, ClusterStatus::Ok);
    EXPECT_EQ(received.uuidWord0, sent.uuidWord0);
    EXPECT_EQ(received.uuidWord1, sent.uuidWord1);
    EXPECT_EQ(received.archetypeTag, 42u);
    EXPECT_EQ(received.ownerSession, SessionId{9001});
    EXPECT_EQ(received.stateBlob, sent.stateBlob);
}
