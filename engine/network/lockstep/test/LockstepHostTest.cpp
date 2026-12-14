//
// Created on 2026/10/01.
//

#include <network/lockstep/LockstepHost.h>

#include <network/NetworkHost.h>
#include <network/detail/ByteCodec.h>

#include "LoopbackBackend.h"
#include "LoopbackHarness.h"
#include "SimpleDeterministicSim.h"

#include <chrono>
#include <gtest/gtest.h>
#include <thread>

using namespace sky::net;
using namespace sky::net::test;

namespace {

    struct Peer {
        LoopbackBackend        backend;
        SimpleDeterministicSim sim;
        NetworkHost            host;
        LockstepHost           lockstep;

        Peer(NetworkRole role, const LockstepConfig &config, uint32_t entityCount = 4)
            : sim(entityCount),
              host(role == NetworkRole::Server ? ServerHostConfig() : ClientHostConfig()),
              lockstep(host, sim, config)
        {
            backend.Init();
            host.AttachBackend(role, &backend);
        }

        void Update(double dt)
        {
            host.Update();
            lockstep.Update(dt);
        }
    };

} // namespace

TEST(LockstepHostTest, BlockingWaitsForAllInputs)
{
    LockstepConfig config;
    SimpleDeterministicSim sim;
    NetworkHost host(ServerHostConfig());
    LockstepHost lockstep(host, sim, config);
    ASSERT_EQ(lockstep.Start(), LockstepResult::Ok);
    lockstep.SetAuthority(true);
    lockstep.SetPlayerCount(2);   // expects two players, but only the local one submits
    lockstep.SetLocalPlayer(0);

    const uint8_t input = 1;
    lockstep.SubmitInput(std::span<const uint8_t>(&input, 1));
    lockstep.Update(1.0 / 30.0);

    EXPECT_TRUE(lockstep.IsWaitingForInputs());
    EXPECT_EQ(lockstep.CurrentFrame(), 0u);
}

TEST(LockstepHostTest, TwoPeersConverge)
{
    LockstepConfig config;
    config.hashCadenceFrames = 0;
    config.inputDelayFrames = 0;

    Peer authority(NetworkRole::Server, config);
    authority.host.SetServer(true);
    authority.host.Listen(NetworkAddress::Parse("loopback:9500"));
    ASSERT_EQ(authority.lockstep.Start(), LockstepResult::Ok);
    authority.lockstep.SetAuthority(true);
    authority.lockstep.SetPlayerCount(2);
    authority.lockstep.SetLocalPlayer(0);

    Peer client(NetworkRole::Client, config);
    ASSERT_EQ(client.lockstep.Start(), LockstepResult::Ok);
    client.lockstep.SetAuthority(false);
    client.lockstep.SetPlayerCount(2);
    client.lockstep.SetLocalPlayer(1);
    client.host.Connect(NetworkAddress::Parse("loopback:9500"));

    // Establish the connection before exchanging inputs.
    for (int i = 0; i < 10; ++i) {
        authority.Update(0.0);
        client.Update(0.0);
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        const uint8_t a = 1;
        const uint8_t b = 2;
        authority.lockstep.SubmitInput(std::span<const uint8_t>(&a, 1));
        client.lockstep.SubmitInput(std::span<const uint8_t>(&b, 1));
        authority.Update(1.0 / 30.0);
        client.Update(1.0 / 30.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (authority.lockstep.CurrentFrame() >= 20 &&
            client.lockstep.CurrentFrame() == authority.lockstep.CurrentFrame()) {
            break;
        }
    }

    EXPECT_GT(authority.lockstep.CurrentFrame(), 10u);
    EXPECT_EQ(client.lockstep.CurrentFrame(), authority.lockstep.CurrentFrame());
    EXPECT_EQ(client.sim.StateHash(), authority.sim.StateHash());
}

TEST(LockstepHostTest, RollbackCorrectsLateInput)
{
    LockstepConfig config;
    config.inputDelayFrames = 0;
    SimpleDeterministicSim sim(2);
    NetworkHost host(ServerHostConfig());
    LockstepHost lockstep(host, sim, config);
    ASSERT_EQ(lockstep.Start(), LockstepResult::Ok);
    lockstep.SetAuthority(true);
    lockstep.SetPlayerCount(1);
    lockstep.SetLocalPlayer(0);

    for (LockstepFrame frame = 0; frame < 5; ++frame) {
        const uint8_t input = 1;
        lockstep.SubmitInput(std::span<const uint8_t>(&input, 1));
        lockstep.Update(1.0 / 30.0);
    }
    ASSERT_EQ(lockstep.CurrentFrame(), 5u);

    const uint8_t corrected = 9;
    ASSERT_EQ(lockstep.ApplyCorrection(2, 0, std::span<const uint8_t>(&corrected, 1)), LockstepResult::Ok);

    // Reference: the same frames but with the corrected input applied from the start.
    SimpleDeterministicSim reference(2);
    const std::vector<std::vector<uint8_t>> expected = {
        {1}, {1}, {9}, {1}, {1}};
    for (LockstepFrame frame = 0; frame < 5; ++frame) {
        reference.Advance(frame, {expected[frame]});
    }
    EXPECT_EQ(sim.StateHash(), reference.StateHash());
}

TEST(LockstepHostTest, RollbackDepthIsBounded)
{
    LockstepConfig config;
    config.rollbackMaxFrames = 2;
    config.inputDelayFrames = 0;
    SimpleDeterministicSim sim(2);
    NetworkHost host(ServerHostConfig());
    LockstepHost lockstep(host, sim, config);
    ASSERT_EQ(lockstep.Start(), LockstepResult::Ok);
    lockstep.SetAuthority(true);
    lockstep.SetPlayerCount(1);
    lockstep.SetLocalPlayer(0);

    for (LockstepFrame frame = 0; frame < 6; ++frame) {
        const uint8_t input = 1;
        lockstep.SubmitInput(std::span<const uint8_t>(&input, 1));
        lockstep.Update(1.0 / 30.0);
    }
    const uint8_t corrected = 9;
    EXPECT_EQ(lockstep.ApplyCorrection(0, 0, std::span<const uint8_t>(&corrected, 1)),
              LockstepResult::RollbackDepthExceeded);
}

TEST(LockstepHostTest, DivergenceIsDetectedAndResynced)
{
    LockstepConfig config;
    config.hashCadenceFrames = 3;
    config.inputDelayFrames = 0;

    Peer authority(NetworkRole::Server, config);
    authority.host.SetServer(true);
    authority.host.Listen(NetworkAddress::Parse("loopback:9510"));
    ASSERT_EQ(authority.lockstep.Start(), LockstepResult::Ok);
    authority.lockstep.SetAuthority(true);
    authority.lockstep.SetPlayerCount(2);
    authority.lockstep.SetLocalPlayer(0);
    authority.sim.InjectDivergence(0);   // authority stays correct

    Peer client(NetworkRole::Client, config);
    ASSERT_EQ(client.lockstep.Start(), LockstepResult::Ok);
    client.lockstep.SetAuthority(false);
    client.lockstep.SetPlayerCount(2);
    client.lockstep.SetLocalPlayer(1);
    client.host.Connect(NetworkAddress::Parse("loopback:9510"));
    client.sim.InjectDivergence(1);      // client diverges once

    for (int i = 0; i < 10; ++i) {
        authority.Update(0.0);
        client.Update(0.0);
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline && client.lockstep.ResyncCount() == 0) {
        const uint8_t a = 1;
        const uint8_t b = 2;
        authority.lockstep.SubmitInput(std::span<const uint8_t>(&a, 1));
        client.lockstep.SubmitInput(std::span<const uint8_t>(&b, 1));
        authority.Update(1.0 / 30.0);
        client.Update(1.0 / 30.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    EXPECT_GT(client.lockstep.DesyncCount(), 0u);
    EXPECT_GT(client.lockstep.ResyncCount(), 0u);
}

TEST(LockstepHostTest, LargeResyncStateFragmentsAndRestoresOverBoundedPayload)
{
    LockstepConfig config;
    config.hashCadenceFrames = 2;
    config.inputDelayFrames  = 0;

    // 512 uint32 entities -> 2048 bytes of state; force a tight 256-byte backend maxPayload to require chunking.
    Peer authority(NetworkRole::Server, config, 512);
    authority.backend.SetMaxPayload(256);
    authority.host.SetServer(true);
    authority.host.Listen(NetworkAddress::Parse("loopback:9520"));
    ASSERT_EQ(authority.lockstep.Start(), LockstepResult::Ok);
    authority.lockstep.SetAuthority(true);
    authority.lockstep.SetPlayerCount(2);
    authority.lockstep.SetLocalPlayer(0);

    Peer client(NetworkRole::Client, config, 512);
    client.backend.SetMaxPayload(256);
    ASSERT_EQ(client.lockstep.Start(), LockstepResult::Ok);
    client.lockstep.SetAuthority(false);
    client.lockstep.SetPlayerCount(2);
    client.lockstep.SetLocalPlayer(1);
    client.host.Connect(NetworkAddress::Parse("loopback:9520"));
    client.sim.InjectDivergence(1);

    for (int i = 0; i < 10; ++i) {
        authority.Update(0.0);
        client.Update(0.0);
    }

    // Submit exactly 2 frames (hashCadenceFrames == 2) so authority emits Hash(1) and waits at frame 2.
    for (int f = 0; f < 2; ++f) {
        const uint8_t a = 3;
        const uint8_t b = 5;
        authority.lockstep.SubmitInput(std::span<const uint8_t>(&a, 1));
        client.lockstep.SubmitInput(std::span<const uint8_t>(&b, 1));
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline && client.lockstep.ResyncCount() == 0) {
        authority.Update(1.0 / 30.0);
        client.Update(1.0 / 30.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    EXPECT_GT(client.lockstep.DesyncCount(), 0u);
    EXPECT_EQ(client.lockstep.ResyncCount(), 1u);
    EXPECT_EQ(client.lockstep.CurrentFrame(), authority.lockstep.CurrentFrame());
    EXPECT_EQ(client.sim.StateHash(), authority.sim.StateHash());
}

TEST(LockstepHostTest, MalformedResyncChunksAndInvalidMessageEnumsAreRejected)
{
    LockstepConfig config;
    config.hashCadenceFrames = 0;
    config.inputDelayFrames  = 0;

    Peer authority(NetworkRole::Server, config, 8);
    authority.host.SetServer(true);
    ConnectionId serverConn = INVALID_CONNECTION_ID;
    authority.host.AddConnectObserver([&](ConnectionId id) { serverConn = id; });
    authority.host.Listen(NetworkAddress::Parse("loopback:9530"));
    ASSERT_EQ(authority.lockstep.Start(), LockstepResult::Ok);
    authority.lockstep.SetAuthority(true);
    authority.lockstep.SetPlayerCount(2);
    authority.lockstep.SetLocalPlayer(0);

    Peer client(NetworkRole::Client, config, 8);
    ASSERT_EQ(client.lockstep.Start(), LockstepResult::Ok);
    client.lockstep.SetAuthority(false);
    client.lockstep.SetPlayerCount(2);
    client.lockstep.SetLocalPlayer(1);
    client.host.Connect(NetworkAddress::Parse("loopback:9530"));

    for (int i = 0; i < 10; ++i) {
        authority.Update(0.0);
        client.Update(0.0);
    }
    ASSERT_TRUE(IsValid(serverConn));

    const uint64_t initialHash = client.sim.StateHash();

    // 1) Invalid LockstepMessage enum values: 0, Count, 255
    for (const uint8_t badType : {uint8_t{0}, static_cast<uint8_t>(LockstepMessage::Count), uint8_t{255}}) {
        ASSERT_EQ(authority.host.Send(serverConn, LOCKSTEP_CHANNEL, std::span<const uint8_t>(&badType, 1),
                                      DeliveryMode::ReliableOrdered),
                  NetResult::Ok);
    }

    // 2) Malformed ResyncChunk: zero chunkCount
    {
        std::vector<uint8_t> msg;
        ByteWriter w(msg);
        w.U8(static_cast<uint8_t>(LockstepMessage::ResyncChunk));
        w.U64(10);
        w.U32(1);
        w.U32(32);
        w.U16(0);
        w.U16(0); // invalid chunkCount == 0
        w.U16(4);
        w.U32(0xDEADBEEFu);
        ASSERT_EQ(authority.host.Send(serverConn, LOCKSTEP_CHANNEL, msg, DeliveryMode::ReliableOrdered), NetResult::Ok);
    }

    // 3) Malformed ResyncChunk: totalSize exceeds LOCKSTEP_MAX_RESYNC_BYTES
    {
        std::vector<uint8_t> msg;
        ByteWriter w(msg);
        w.U8(static_cast<uint8_t>(LockstepMessage::ResyncChunk));
        w.U64(10);
        w.U32(2);
        w.U32(LOCKSTEP_MAX_RESYNC_BYTES + 1u);
        w.U16(0);
        w.U16(2);
        w.U16(4);
        w.U32(0x11223344u);
        ASSERT_EQ(authority.host.Send(serverConn, LOCKSTEP_CHANNEL, msg, DeliveryMode::ReliableOrdered), NetResult::Ok);
    }

    // 4) Malformed ResyncChunk: orphan chunkIndex == 1 without chunk 0
    {
        std::vector<uint8_t> msg;
        ByteWriter w(msg);
        w.U8(static_cast<uint8_t>(LockstepMessage::ResyncChunk));
        w.U64(10);
        w.U32(3);
        w.U32(32);
        w.U16(1);
        w.U16(2);
        w.U16(4);
        w.U32(0x55667788u);
        ASSERT_EQ(authority.host.Send(serverConn, LOCKSTEP_CHANNEL, msg, DeliveryMode::ReliableOrdered), NetResult::Ok);
    }

    for (int i = 0; i < 10; ++i) {
        authority.Update(0.0);
        client.Update(0.0);
    }
    EXPECT_EQ(client.lockstep.ResyncCount(), 0u);
    EXPECT_EQ(client.sim.StateHash(), initialHash);
}

TEST(LockstepHostTest, DeterministicTraceRecordsAndDetectsFirstDivergentFrame)
{
    LockstepConfig config;
    config.tickRateHz        = 30;
    config.inputDelayFrames  = 0;
    config.rollbackMaxFrames = 8;
    config.hashCadenceFrames = 0;
    config.enablePrediction  = true;

    Peer authority(NetworkRole::Server, config);
    authority.host.SetServer(true);
    authority.host.Listen(NetworkAddress::Parse("loopback:9507"));
    ASSERT_EQ(authority.lockstep.Start(), LockstepResult::Ok);
    authority.lockstep.SetAuthority(true);
    authority.lockstep.SetPlayerCount(2);
    authority.lockstep.SetLocalPlayer(0);

    Peer client(NetworkRole::Client, config);
    ASSERT_EQ(client.lockstep.Start(), LockstepResult::Ok);
    client.lockstep.SetAuthority(false);
    client.lockstep.SetPlayerCount(2);
    client.lockstep.SetLocalPlayer(1);
    client.host.Connect(NetworkAddress::Parse("loopback:9507"));

    DeterministicTraceRecorder authTrace;
    DeterministicTraceRecorder clientTrace;
    authority.lockstep.SetTraceRecorder(&authTrace);
    client.lockstep.SetTraceRecorder(&clientTrace);

    for (int i = 0; i < 4; ++i) {
        authority.Update(0.0);
        client.Update(0.0);
    }

    for (int i = 0; i < 6; ++i) {
        const uint8_t aIn = static_cast<uint8_t>(i + 1);
        const uint8_t cIn = static_cast<uint8_t>(i + 10);
        authority.lockstep.SubmitInput(std::span<const uint8_t>(&aIn, 1));
        client.lockstep.SubmitInput(std::span<const uint8_t>(&cIn, 1));
        for (int p = 0; p < 4; ++p) {
            authority.Update(p == 0 ? (1.0 / 30.0) : 0.0);
            client.Update(p == 0 ? (1.0 / 30.0) : 0.0);
        }
    }

    ASSERT_GE(authTrace.Entries().size(), 4u);
    ASSERT_EQ(authTrace.Entries().size(), clientTrace.Entries().size());
    const TraceDiff match = CompareTraces(authTrace.Entries(), clientTrace.Entries());
    EXPECT_TRUE(match.equal);
    EXPECT_EQ(match.comparedFrames, authTrace.Entries().size());

    // Round-trip trace serialization and inject divergence at frame 2.
    std::vector<uint8_t> serialized;
    clientTrace.Serialize(serialized);
    DeterministicTraceRecorder loaded;
    ASSERT_TRUE(loaded.Deserialize(serialized));
    loaded.Record(2, loaded.Entries()[2].stateHash ^ 0x1ull);

    const TraceDiff diff = CompareTraces(authTrace.Entries(), loaded.Entries());
    EXPECT_FALSE(diff.equal);
    EXPECT_EQ(diff.firstDivergentFrame, 2u);
}

TEST(LockstepHostTest, RollbackTelemetryAndCpuBudgetGuard)
{
    LockstepConfig config;
    config.tickRateHz        = 30;
    config.inputDelayFrames  = 0;
    config.rollbackMaxFrames = 8;
    config.hashCadenceFrames = 0;
    config.rollbackBudgetMs  = 50.0;
    config.enablePrediction  = true;

    Peer authority(NetworkRole::Server, config);
    authority.host.SetServer(true);
    authority.host.Listen(NetworkAddress::Parse("loopback:9508"));
    ASSERT_EQ(authority.lockstep.Start(), LockstepResult::Ok);
    authority.lockstep.SetAuthority(true);
    authority.lockstep.SetPlayerCount(2);
    authority.lockstep.SetLocalPlayer(0);

    Peer client(NetworkRole::Client, config);
    ASSERT_EQ(client.lockstep.Start(), LockstepResult::Ok);
    client.lockstep.SetAuthority(false);
    client.lockstep.SetPlayerCount(2);
    client.lockstep.SetLocalPlayer(1);
    client.host.Connect(NetworkAddress::Parse("loopback:9508"));

    for (int i = 0; i < 4; ++i) {
        authority.Update(0.0);
        client.Update(0.0);
    }

    for (int i = 0; i < 4; ++i) {
        const uint8_t aIn = 1;
        const uint8_t cIn = 2;
        authority.lockstep.SubmitInput(std::span<const uint8_t>(&aIn, 1));
        client.lockstep.SubmitInput(std::span<const uint8_t>(&cIn, 1));
        for (int p = 0; p < 4; ++p) {
            authority.Update(p == 0 ? (1.0 / 30.0) : 0.0);
            client.Update(p == 0 ? (1.0 / 30.0) : 0.0);
        }
    }

    const uint8_t corrected = 99;
    ASSERT_EQ(client.lockstep.ApplyCorrection(1, 0, std::span<const uint8_t>(&corrected, 1)), LockstepResult::Ok);
    const LockstepStats stats = client.lockstep.GetStats();
    EXPECT_EQ(stats.rollbackCount, 1u);
    EXPECT_GE(stats.rollbackFramesSimulated, 1u);
    EXPECT_EQ(stats.budgetExceededResyncs, 0u);
}

TEST(LockstepHostTest, OverCapacityPeerRejectedAndNestedDoubleRollbackRemainsExact)
{
    LockstepConfig config;
    config.inputDelayFrames  = 0;
    config.rollbackMaxFrames = 8;
    config.hashCadenceFrames = 0;
    config.enablePrediction  = true;

    Peer authority(NetworkRole::Server, config);
    authority.host.SetServer(true);
    authority.host.Listen(NetworkAddress::Parse("loopback:9541"));
    ASSERT_EQ(authority.lockstep.Start(), LockstepResult::Ok);
    authority.lockstep.SetAuthority(true);
    authority.lockstep.SetPlayerCount(2);
    authority.lockstep.SetLocalPlayer(0);

    Peer client1(NetworkRole::Client, config);
    ASSERT_EQ(client1.lockstep.Start(), LockstepResult::Ok);
    client1.lockstep.SetAuthority(false);
    client1.lockstep.SetPlayerCount(2);
    client1.lockstep.SetLocalPlayer(1);
    client1.host.Connect(NetworkAddress::Parse("loopback:9541"));

    for (int i = 0; i < 6; ++i) {
        authority.Update(0.0);
        client1.Update(0.0);
    }

    // Second remote peer exceeds playerCount=2 -> authority disconnects it cleanly without OOB.
    Peer extraClient(NetworkRole::Client, config);
    bool extraDisconnected = false;
    extraClient.host.AddDisconnectObserver([&](ConnectionId, DisconnectReason) { extraDisconnected = true; });
    ASSERT_EQ(extraClient.lockstep.Start(), LockstepResult::Ok);
    extraClient.lockstep.SetAuthority(false);
    extraClient.lockstep.SetPlayerCount(2);
    extraClient.lockstep.SetLocalPlayer(1);
    extraClient.host.Connect(NetworkAddress::Parse("loopback:9541"));
    for (int i = 0; i < 10; ++i) {
        authority.Update(0.0);
        client1.Update(0.0);
        extraClient.Update(0.0);
    }
    EXPECT_TRUE(extraDisconnected);

    // Advance 4 predicted frames on client1, then apply two nested corrections (frame 0, then frame 1).
    for (int f = 0; f < 4; ++f) {
        const uint8_t cIn = 1;
        client1.lockstep.SubmitInput(std::span<const uint8_t>(&cIn, 1));
        client1.Update(1.0 / 30.0);
    }
    ASSERT_EQ(client1.lockstep.CurrentFrame(), 4u);

    const uint8_t fix0 = 10;
    const uint8_t fix1 = 20;
    ASSERT_EQ(client1.lockstep.ApplyCorrection(0, 0, std::span<const uint8_t>(&fix0, 1)), LockstepResult::Ok);
    ASSERT_EQ(client1.lockstep.ApplyCorrection(1, 0, std::span<const uint8_t>(&fix1, 1)), LockstepResult::Ok);

    // Compute exact reference simulation for frames 0..3 with inputs: (10,1), (20,1), (0,1), (0,1).
    SimpleDeterministicSim reference(4);
    const std::vector<std::vector<uint8_t>> expectedInputs[4] = {
        {{10}, {1}},
        {{20}, {1}},
        {{}, {1}},
        {{}, {1}},
    };
    for (LockstepFrame f = 0; f < 4; ++f) {
        reference.Advance(f, expectedInputs[f]);
    }
    EXPECT_EQ(client1.sim.StateHash(), reference.StateHash());
}
