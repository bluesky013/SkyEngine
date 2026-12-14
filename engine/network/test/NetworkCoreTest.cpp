//
// Created on 2026/09/25.
//

#include <network/NetworkAddress.h>
#include <network/NetworkBackendRegistry.h>
#include <network/NetworkHost.h>
#include <network/detail/ByteCodec.h>

#include "Harness.h"

#include <gtest/gtest.h>
#include <string>
#include <vector>

using namespace sky::net;
using namespace sky::net::test;

TEST(NetworkAddressTest, ParseAndFormatIPv4)
{
    NetworkAddress address = NetworkAddress::Parse("127.0.0.1:7777");
    EXPECT_EQ(address.family, NetworkAddress::Family::IPv4);
    EXPECT_EQ(address.host, "127.0.0.1");
    EXPECT_EQ(address.port, 7777);
    EXPECT_TRUE(address.IsValid());
    EXPECT_EQ(address.ToString(), "127.0.0.1:7777");
}

TEST(NetworkAddressTest, ParseAndFormatIPv6)
{
    NetworkAddress address = NetworkAddress::Parse("[::1]:8080");
    EXPECT_EQ(address.family, NetworkAddress::Family::IPv6);
    EXPECT_EQ(address.host, "::1");
    EXPECT_EQ(address.port, 8080);
    EXPECT_EQ(address.ToString(), "[::1]:8080");
}

TEST(NetworkAddressTest, ParseRejectsMalformed)
{
    EXPECT_FALSE(NetworkAddress::Parse("noport").IsValid());
    EXPECT_FALSE(NetworkAddress::Parse("host:99999").IsValid());
}

TEST(NetworkConnectionIdTest, DefaultHandleIsInvalid)
{
    EXPECT_FALSE(IsValid(INVALID_CONNECTION_ID));
    EXPECT_TRUE(IsValid(ConnectionId{1, 1}));
}

TEST(NetworkRegistryTest, RegisterResolveByRole)
{
    auto &registry = NetworkBackendRegistry::Get();
    registry.Clear();

    EXPECT_TRUE(registry.Register(NetworkRole::Client, new LoopbackBackend()));
    EXPECT_TRUE(registry.Register(NetworkRole::Server, new LoopbackBackend()));
    EXPECT_TRUE(registry.Has(NetworkRole::Client));
    EXPECT_TRUE(registry.Has(NetworkRole::Server));
    EXPECT_FALSE(registry.Has(NetworkRole::Cluster));

    EXPECT_NE(registry.Get(NetworkRole::Client), nullptr);
    EXPECT_NE(registry.Get(NetworkRole::Server), nullptr);
    EXPECT_NE(registry.Get(NetworkRole::Client), registry.Get(NetworkRole::Server));

    registry.Unregister(NetworkRole::Client);
    EXPECT_FALSE(registry.Has(NetworkRole::Client));
    EXPECT_TRUE(registry.Has(NetworkRole::Server));
    registry.Clear();
}

TEST(NetworkTransportTest, SendReceiveInOrder)
{
    NetPair pair;
    pair.ConnectAndSettle();
    ASSERT_EQ(pair.serverConnected, 1);
    ASSERT_EQ(pair.clientConnected, 1);

    std::vector<std::string> received;
    pair.server->SetMessageHandler([&](ConnectionId, ChannelId channel, MessageSequence, std::span<const uint8_t> payload) {
        EXPECT_EQ(channel, 3);
        received.emplace_back(reinterpret_cast<const char *>(payload.data()), payload.size());
    });

    for (int i = 0; i < 3; ++i) {
        const std::string text = "msg" + std::to_string(i);
        ASSERT_EQ(pair.client->Send(pair.clientConn, 3,
                                    std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(text.data()), text.size()),
                                    DeliveryMode::ReliableOrdered),
                  NetResult::Ok);
    }
    pair.Pump(4);

    ASSERT_EQ(received.size(), 3u);
    EXPECT_EQ(received[0], "msg0");
    EXPECT_EQ(received[1], "msg1");
    EXPECT_EQ(received[2], "msg2");
}

TEST(NetworkTransportTest, SequencedDeliveryExposesSequence)
{
    NetPair pair;
    pair.ConnectAndSettle();

    std::vector<MessageSequence> sequences;
    pair.server->SetMessageHandler([&](ConnectionId, ChannelId, MessageSequence sequence, std::span<const uint8_t>) {
        sequences.push_back(sequence);
    });

    for (int i = 0; i < 3; ++i) {
        uint8_t byte = static_cast<uint8_t>(i);
        ASSERT_EQ(pair.client->Send(pair.clientConn, 1, std::span<const uint8_t>(&byte, 1),
                                    DeliveryMode::UnreliableSequenced),
                  NetResult::Ok);
    }
    pair.Pump(4);

    ASSERT_EQ(sequences.size(), 3u);
    EXPECT_LT(sequences[0], sequences[1]);
    EXPECT_LT(sequences[1], sequences[2]);
}

TEST(NetworkTransportTest, OversizedPayloadRejected)
{
    NetPair pair;
    pair.ConnectAndSettle();

    std::vector<uint8_t> big(4000, 0);
    EXPECT_EQ(pair.client->Send(pair.clientConn, 1, big, DeliveryMode::ReliableOrdered),
              NetResult::PayloadTooLarge);
}

TEST(NetworkTransportTest, SendOnInvalidHandleFails)
{
    NetPair pair;
    pair.ConnectAndSettle();

    uint8_t byte = 0;
    EXPECT_EQ(pair.client->Send(INVALID_CONNECTION_ID, 1, std::span<const uint8_t>(&byte, 1),
                                DeliveryMode::ReliableOrdered),
              NetResult::NotConnected);
}

TEST(NetworkTransportTest, StatsReportActiveConnection)
{
    NetPair pair;
    pair.ConnectAndSettle();

    NetworkHostStats stats = pair.server->GetStats();
    EXPECT_EQ(stats.activeConnections, 1u);
    EXPECT_EQ(stats.laneCount, 1u);
}

TEST(NetworkTransportTest, UnsupportedDeliveryModeRejected)
{
    LoopbackBackend serverBackend;
    LoopbackBackend clientBackend;
    clientBackend.SetUnreliableSupported(false);

    NetworkHostConfig serverConfig;
    serverConfig.role = NetworkRole::Server;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    server.AttachBackend(NetworkRole::Server, &serverBackend);
    server.Listen(NetworkAddress::Parse(LOOPBACK_ADDR));

    NetworkHostConfig clientConfig;
    clientConfig.role = NetworkRole::Client;
    NetworkHost client(clientConfig);
    client.AttachBackend(NetworkRole::Client, &clientBackend);

    ConnectionId clientConn = INVALID_CONNECTION_ID;
    client.SetConnectHandler([&](ConnectionId id) { clientConn = id; });
    client.Connect(NetworkAddress::Parse(LOOPBACK_ADDR));
    for (int i = 0; i < 10; ++i) {
        client.Update();
        server.Update();
    }

    ASSERT_TRUE(IsValid(clientConn));
    uint8_t byte = 0;
    EXPECT_EQ(client.Send(clientConn, 1, std::span<const uint8_t>(&byte, 1), DeliveryMode::Unreliable),
              NetResult::UnsupportedDeliveryMode);
    EXPECT_EQ(client.Send(clientConn, 1, std::span<const uint8_t>(&byte, 1), DeliveryMode::ReliableOrdered),
              NetResult::Ok);
}

TEST(NetworkTransportTest, EffectiveUserPayloadLimitAccountsForHostFrameHeader)
{
    NetPair pair;
    pair.ConnectAndSettle();

    const uint32_t expectedLimit = pair.clientBackend.GetCaps().maxPayload - HOST_FRAME_HEADER_SIZE;
    EXPECT_EQ(pair.client->GetMaxUserPayload(NetworkRole::Client), expectedLimit);
    EXPECT_EQ(pair.client->GetMaxUserPayload(pair.clientConn), expectedLimit);

    std::vector<uint8_t> exact(expectedLimit, 0x5A);
    EXPECT_EQ(pair.client->Send(pair.clientConn, 1, exact, DeliveryMode::ReliableOrdered), NetResult::Ok);

    std::vector<uint8_t> over(expectedLimit + 1, 0x5A);
    EXPECT_EQ(pair.client->Send(pair.clientConn, 1, over, DeliveryMode::ReliableOrdered),
              NetResult::PayloadTooLarge);

    uint8_t byte = 1;
    EXPECT_EQ(pair.client->Send(pair.clientConn, CONTROL_CHANNEL, std::span<const uint8_t>(&byte, 1),
                                DeliveryMode::ReliableOrdered),
              NetResult::InvalidArgument);
    EXPECT_EQ(pair.client->Send(pair.clientConn, 1, std::span<const uint8_t>(&byte, 1), DeliveryMode::Count),
              NetResult::UnsupportedDeliveryMode);
}

TEST(NetworkTransportTest, ChannelMultiplexingAndObserversCoexist)
{
    NetPair pair;
    pair.ConnectAndSettle();

    std::vector<uint8_t> ch1;
    std::vector<uint8_t> ch5;
    std::vector<uint8_t> fallback;

    EXPECT_EQ(pair.server->RegisterChannelHandler(CONTROL_CHANNEL,
                                                  [](ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t>) {}),
              NetResult::InvalidArgument);
    EXPECT_EQ(pair.server->RegisterChannelHandler(1, {}), NetResult::InvalidArgument);

    ASSERT_EQ(pair.server->RegisterChannelHandler(
                  1, [&](ConnectionId, ChannelId channel, MessageSequence, std::span<const uint8_t> payload) {
                      EXPECT_EQ(channel, 1u);
                      ch1.insert(ch1.end(), payload.begin(), payload.end());
                  }),
              NetResult::Ok);
    EXPECT_EQ(pair.server->RegisterChannelHandler(
                  1, [](ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t>) {}),
              NetResult::AlreadyExists);
    ASSERT_EQ(pair.server->RegisterChannelHandler(
                  5, [&](ConnectionId, ChannelId channel, MessageSequence, std::span<const uint8_t> payload) {
                      EXPECT_EQ(channel, 5u);
                      ch5.insert(ch5.end(), payload.begin(), payload.end());
                  }),
              NetResult::Ok);
    pair.server->SetMessageHandler([&](ConnectionId, ChannelId channel, MessageSequence, std::span<const uint8_t> payload) {
        EXPECT_EQ(channel, 9u);
        fallback.insert(fallback.end(), payload.begin(), payload.end());
    });

    int observerA = 0;
    int observerB = 0;
    const auto tokenA = pair.server->AddDisconnectObserver([&](ConnectionId, DisconnectReason) { ++observerA; });
    const auto tokenB = pair.server->AddDisconnectObserver([&](ConnectionId, DisconnectReason) { ++observerB; });

    const uint8_t b1 = 0x11;
    const uint8_t b5 = 0x55;
    const uint8_t b9 = 0x99;
    EXPECT_EQ(pair.client->Send(pair.clientConn, 1, std::span<const uint8_t>(&b1, 1), DeliveryMode::ReliableOrdered),
              NetResult::Ok);
    EXPECT_EQ(pair.client->Send(pair.clientConn, 5, std::span<const uint8_t>(&b5, 1), DeliveryMode::ReliableOrdered),
              NetResult::Ok);
    EXPECT_EQ(pair.client->Send(pair.clientConn, 9, std::span<const uint8_t>(&b9, 1), DeliveryMode::ReliableOrdered),
              NetResult::Ok);
    pair.Pump(4);

    ASSERT_EQ(ch1.size(), 1u);
    EXPECT_EQ(ch1[0], 0x11);
    ASSERT_EQ(ch5.size(), 1u);
    EXPECT_EQ(ch5[0], 0x55);
    ASSERT_EQ(fallback.size(), 1u);
    EXPECT_EQ(fallback[0], 0x99);

    pair.server->UnregisterChannelHandler(5);
    pair.server->RemoveDisconnectObserver(tokenA);
    pair.client->Disconnect(pair.clientConn, DisconnectReason::LocalClose);
    pair.Pump(4);

    EXPECT_EQ(observerA, 0);
    EXPECT_EQ(observerB, 1);
    pair.server->RemoveDisconnectObserver(tokenB);
}

TEST(NetworkTransportTest, MalformedHostFramesAndControlEnumsCountProtocolErrors)
{
    NetPair pair;
    pair.ConnectAndSettle();

    INetConnection *rawClient = pair.clientBackend.GetConnection(pair.clientConn);
    ASSERT_NE(rawClient, nullptr);

    // 1) Truncated frame (< 2 bytes)
    const uint8_t shortFrame[1] = {1};
    ASSERT_EQ(rawClient->Send(0, shortFrame, DeliveryMode::ReliableOrdered), NetResult::Ok);
    // 2) Unknown non-zero frame flags
    const uint8_t badFlags[3] = {1, 0x01, 0xAA};
    ASSERT_EQ(rawClient->Send(0, badFlags, DeliveryMode::ReliableOrdered), NetResult::Ok);
    // 3) Control message with type == 0 (below first valid)
    const uint8_t ctrlZero[3] = {CONTROL_CHANNEL, 0, 0};
    ASSERT_EQ(rawClient->Send(0, ctrlZero, DeliveryMode::ReliableOrdered), NetResult::Ok);
    // 4) Control message with type == Count
    const uint8_t ctrlCount[3] = {CONTROL_CHANNEL, 0, static_cast<uint8_t>(NetControlType::Count)};
    ASSERT_EQ(rawClient->Send(0, ctrlCount, DeliveryMode::ReliableOrdered), NetResult::Ok);
    // 5) Control message with type == 255
    const uint8_t ctrlMax[3] = {CONTROL_CHANNEL, 0, 0xFF};
    ASSERT_EQ(rawClient->Send(0, ctrlMax, DeliveryMode::ReliableOrdered), NetResult::Ok);

    pair.Pump(6);
    EXPECT_EQ(pair.server->GetStats().protocolErrors, 5u);
}

TEST(NetworkCodecTest, ReadEnumCheckedRejectsInvalidAndPreservesOutput)
{
    // Contiguous enum starting at 1 (NetControlType)
    const uint8_t rawValues[] = {
        static_cast<uint8_t>(NetControlType::Heartbeat), // last valid
        0u,                                              // below min
        static_cast<uint8_t>(NetControlType::Count),     // exclusive sentinel
        255u                                             // max uint8_t
    };

    {
        ByteReader reader(std::span<const uint8_t>(&rawValues[0], 1));
        NetControlType out = NetControlType::Hello;
        EXPECT_TRUE(ReadEnumChecked(reader, out, NetControlType::Hello));
        EXPECT_EQ(out, NetControlType::Heartbeat);
    }
    for (size_t i = 1; i < sizeof(rawValues); ++i) {
        ByteReader reader(std::span<const uint8_t>(&rawValues[i], 1));
        NetControlType out = NetControlType::HelloAck;
        EXPECT_FALSE(ReadEnumChecked(reader, out, NetControlType::Hello));
        EXPECT_EQ(out, NetControlType::HelloAck);
    }

    // Contiguous enum starting at 0 (DeliveryMode)
    const uint8_t modeValues[] = {
        static_cast<uint8_t>(DeliveryMode::Unreliable),
        static_cast<uint8_t>(DeliveryMode::Count),
        255u
    };
    {
        ByteReader reader(std::span<const uint8_t>(&modeValues[0], 1));
        DeliveryMode out = DeliveryMode::ReliableOrdered;
        EXPECT_TRUE(ReadEnumChecked(reader, out));
        EXPECT_EQ(out, DeliveryMode::Unreliable);
    }
    for (size_t i = 1; i < sizeof(modeValues); ++i) {
        ByteReader reader(std::span<const uint8_t>(&modeValues[i], 1));
        DeliveryMode out = DeliveryMode::ReliableUnordered;
        EXPECT_FALSE(ReadEnumChecked(reader, out));
        EXPECT_EQ(out, DeliveryMode::ReliableUnordered);
    }
}

TEST(NetworkChannelsTest, ReservedEngineChannelsAreDistinctAndBelowUserBase)
{
    const ChannelId reserved[] = {
        CONTROL_CHANNEL,
        REPLICATION_STATE_CHANNEL,
        REPLICATION_EVENT_CHANNEL,
        PREDICTION_INPUT_CHANNEL,
        LOCKSTEP_CHANNEL,
        CHANNEL_WORLD_LIFECYCLE,
        CHANNEL_CLUSTER_RPC,
    };
    for (size_t i = 0; i < sizeof(reserved); ++i) {
        EXPECT_LT(reserved[i], CHANNEL_USER_BASE);
        for (size_t j = i + 1u; j < sizeof(reserved); ++j) {
            EXPECT_NE(reserved[i], reserved[j]);
        }
    }
    EXPECT_GE(CHANNEL_USER_BASE, 16u);
}
