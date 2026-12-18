//
// Created on 2026/12/13.
//

#include <network/prediction/AdaptiveInterpolation.h>
#include <network/prediction/LagCompensation.h>
#include <network/prediction/PredictedReplicationRecord.h>
#include <network/prediction/PredictionHost.h>
#include <network/prediction/RewindHistoryBuffer.h>
#include <network/prediction/VisualErrorSmoother.h>

#include <network/LoopbackTransport.h>
#include <network/detail/ByteCodec.h>
#include <network/replication/ReplicationHost.h>

#include "LoopbackHarness.h"

#include <cmath>
#include <cstring>
#include <deque>
#include <gtest/gtest.h>
#include <memory>
#include <vector>

using namespace sky::net;
using namespace sky::net::test;

namespace {

    struct LoopbackPair {
        LoopbackHub       hub;
        LoopbackTransport serverBackend;
        LoopbackTransport clientBackend;
        NetworkHost       server;
        NetworkHost       client;
        ConnectionId      serverConn = INVALID_CONNECTION_ID;
        ConnectionId      clientConn = INVALID_CONNECTION_ID;

        LoopbackPair()
            : serverBackend(hub),
              clientBackend(hub),
              server(ServerHostConfig()),
              client(ClientHostConfig())
        {
            serverBackend.Init();
            clientBackend.Init();
            server.SetServer(true);
            server.SetTokenCodec(ResumeTokenCodec(0x50524544ull));
            server.AttachTransport(NetworkRole::Server, &serverBackend);
            client.AttachTransport(NetworkRole::Client, &clientBackend);
            server.AddConnectObserver([this](ConnectionId id) { serverConn = id; });
            client.AddConnectObserver([this](ConnectionId id) { clientConn = id; });
        }

        ~LoopbackPair()
        {
            client.Stop();
            server.Stop();
            clientBackend.Shutdown();
            serverBackend.Shutdown();
        }

        bool ConnectAndSettle(const char *addr = "127.0.0.1:41500")
        {
            if (!server.Listen(NetworkAddress::Parse(addr))) {
                return false;
            }
            client.Connect(NetworkAddress::Parse(addr));
            PumpBoth(client, server, 8);
            return IsValid(serverConn) && IsValid(clientConn);
        }

        void Pump(int iterations = 6) { PumpBoth(client, server, iterations); }
    };

    struct MoveInput {
        float vx = 0.0f;
        float vz = 0.0f;
    };

    std::vector<uint8_t> EncodeMoveInput(float vx, float vz)
    {
        std::vector<uint8_t> out;
        ByteWriter writer(out);
        uint32_t ux = 0;
        uint32_t uz = 0;
        std::memcpy(&ux, &vx, sizeof(ux));
        std::memcpy(&uz, &vz, sizeof(uz));
        writer.U32(ux);
        writer.U32(uz);
        return out;
    }

    bool DecodeMoveInput(std::span<const uint8_t> bytes, MoveInput &out)
    {
        ByteReader reader(bytes);
        uint32_t ux = 0;
        uint32_t uz = 0;
        if (!reader.U32(ux) || !reader.U32(uz) || !reader.Rest().empty()) {
            return false;
        }
        std::memcpy(&out.vx, &ux, sizeof(ux));
        std::memcpy(&out.vz, &uz, sizeof(uz));
        return true;
    }

    class KinematicActor final : public IPredictedEntity {
    public:
        PredictionVec3 pos;
        float          maxSpeed     = 10.0f;
        float          windX        = 0.0f;
        float          wallMaxX     = 1000.0f;
        bool           rejectInputs = false;
        uint32_t       simSteps     = 0;

        void CapturePredictedState(std::vector<uint8_t> &out) const override
        {
            out.clear();
            ByteWriter writer(out);
            uint32_t ux = 0;
            uint32_t uy = 0;
            uint32_t uz = 0;
            std::memcpy(&ux, &pos.x, sizeof(ux));
            std::memcpy(&uy, &pos.y, sizeof(uy));
            std::memcpy(&uz, &pos.z, sizeof(uz));
            writer.U32(ux);
            writer.U32(uy);
            writer.U32(uz);
        }

        bool RestorePredictedState(std::span<const uint8_t> state) override
        {
            ByteReader reader(state);
            uint32_t ux = 0;
            uint32_t uy = 0;
            uint32_t uz = 0;
            if (!reader.U32(ux) || !reader.U32(uy) || !reader.U32(uz) || !reader.Rest().empty()) {
                return false;
            }
            std::memcpy(&pos.x, &ux, sizeof(ux));
            std::memcpy(&pos.y, &uy, sizeof(uy));
            std::memcpy(&pos.z, &uz, sizeof(uz));
            return true;
        }

        bool ValidateInput(std::span<const uint8_t> rawInput, std::vector<uint8_t> &sanitized) const override
        {
            if (rejectInputs) {
                return false;
            }
            MoveInput move;
            if (!DecodeMoveInput(rawInput, move)) {
                return false;
            }
            if (!std::isfinite(move.vx) || !std::isfinite(move.vz)) {
                return false;
            }
            const float speed = std::sqrt(move.vx * move.vx + move.vz * move.vz);
            if (speed > maxSpeed && speed > 0.0f) {
                const float scale = maxSpeed / speed;
                move.vx *= scale;
                move.vz *= scale;
            }
            sanitized = EncodeMoveInput(move.vx, move.vz);
            return true;
        }

        void SimulateInput(std::span<const uint8_t> input, double fixedDt) override
        {
            MoveInput move;
            if (!DecodeMoveInput(input, move)) {
                return;
            }
            const float dt = static_cast<float>(fixedDt);
            pos.x += (move.vx + windX) * dt;
            pos.z += move.vz * dt;
            if (pos.x > wallMaxX) {
                pos.x = wallMaxX;
            }
            ++simSteps;
        }

        PredictionVec3 GetLogicalPosition() const override { return pos; }
    };

    class SimpleReplicationSource final : public IReplicationSource {
    public:
        void AddRecord(IReplicationRecord *rec) { records.push_back(rec); }

        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override
        {
            for (IReplicationRecord *rec : records) {
                fn(*rec);
            }
        }

        IReplicationRecord *FindReplica(ReplicatedEntityId entity, ReplicationTypeId type) override
        {
            for (IReplicationRecord *rec : records) {
                if (rec->Entity() == entity && rec->Type() == type) {
                    return rec;
                }
            }
            return nullptr;
        }

        IReplicationRecord *CreateReplica(ReplicatedEntityId, ReplicationTypeId) override { return nullptr; }
        bool                DestroyReplica(ReplicatedEntityId, ReplicationTypeId) override { return false; }

    private:
        std::vector<IReplicationRecord *> records;
    };

    // Deterministic latency + jitter + packet loss transport for end-to-end weak-network tests.
    class SimulatedLinkTransport final : public ITransport {
    public:
        struct LinkConfig {
            uint64_t oneWayLatencyMs = 40;
            uint64_t jitterMs        = 15;
            uint32_t dropUnreliableN = 5;
        };

        explicit SimulatedLinkTransport(LinkConfig cfg) : linkConfig(cfg) {}

        void     SetPeer(SimulatedLinkTransport *other) { peer = other; }
        void     SetTimeMs(uint64_t now) { nowMs = now; }
        uint64_t GetDroppedCount() const { return droppedCount; }

        const NetworkBackendCaps &GetCaps() const override { return caps; }
        bool                      Init() override { return true; }
        void                      Shutdown() override {}

        bool Listen(const ListenDesc &desc, NetworkAddress *boundOut) override
        {
            isListener = true;
            listenAddr = desc.address;
            if (boundOut != nullptr) {
                *boundOut = desc.address;
            }
            return true;
        }
        void           StopListen() override { isListener = false; }
        bool           IsListening() const override { return isListener; }
        NetworkAddress GetListenAddress() const override { return listenAddr; }

        ConnectionId Connect(const ConnectDesc &) override
        {
            localConnId         = ConnectionId{1, 1};
            connectEventPending = true;
            if (peer != nullptr) {
                peer->localConnId         = ConnectionId{1, 1};
                peer->connectEventPending = true;
            }
            return localConnId;
        }

        uint32_t Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t) override
        {
            uint32_t delivered = 0;
            if (connectEventPending && delivered < maxEvents) {
                connectEventPending = false;
                sink.OnConnected(localConnId);
                ++delivered;
            }
            while (!delayedInbox.empty() && delivered < maxEvents) {
                if (delayedInbox.front().deliverAtMs > nowMs) {
                    break;
                }
                auto pkt = std::move(delayedInbox.front());
                delayedInbox.pop_front();
                sink.OnMessage(localConnId, pkt.channel, pkt.seq, pkt.payload);
                ++delivered;
            }
            return delivered;
        }

        NetResult Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                       DeliveryMode mode) override
        {
            if (id != localConnId) {
                return NetResult::NotConnected;
            }
            return Transmit(channel, payload, mode);
        }

        void     Close(ConnectionId, DisconnectReason) override {}
        uint32_t GetRttMs(ConnectionId) const override { return static_cast<uint32_t>(linkConfig.oneWayLatencyMs * 2u); }

    private:
        struct DelayedPacket {
            uint64_t             deliverAtMs = 0;
            ChannelId            channel     = 0;
            MessageSequence      seq         = 0;
            std::vector<uint8_t> payload;
        };

        static NetworkBackendCaps MakeCaps()
        {
            NetworkBackendCaps c;
            c.reliable    = true;
            c.unreliable  = true;
            c.ordered     = true;
            c.client      = true;
            c.server      = true;
            c.maxPayload  = 1200;
            return c;
        }

        NetResult Transmit(ChannelId channel, std::span<const uint8_t> payload, DeliveryMode mode)
        {
            if (peer == nullptr) {
                return NetResult::NotConnected;
            }
            const bool unreliable = (mode == DeliveryMode::Unreliable || mode == DeliveryMode::UnreliableSequenced);
            ++sendCount;
            if (unreliable && linkConfig.dropUnreliableN > 0u && (sendCount % linkConfig.dropUnreliableN) == 0u) {
                ++droppedCount;
                return NetResult::Ok;
            }
            const uint64_t jitter = linkConfig.jitterMs > 0u ? ((sendCount * 7u) % (linkConfig.jitterMs + 1u)) : 0u;
            DelayedPacket  pkt;
            pkt.deliverAtMs = nowMs + linkConfig.oneWayLatencyMs + jitter;
            pkt.channel     = channel;
            pkt.seq         = sendCount;
            pkt.payload.assign(payload.begin(), payload.end());

            auto pos = peer->delayedInbox.end();
            if (unreliable) {
                pos = std::find_if(peer->delayedInbox.begin(), peer->delayedInbox.end(),
                                   [&](const DelayedPacket &item) { return item.deliverAtMs > pkt.deliverAtMs; });
            } else if (!peer->delayedInbox.empty() && pkt.deliverAtMs < peer->delayedInbox.back().deliverAtMs) {
                pkt.deliverAtMs = peer->delayedInbox.back().deliverAtMs;
            }
            peer->delayedInbox.insert(pos, std::move(pkt));
            return NetResult::Ok;
        }

        NetworkBackendCaps        caps = MakeCaps();
        LinkConfig                linkConfig;
        SimulatedLinkTransport   *peer                = nullptr;
        bool                      isListener          = false;
        NetworkAddress            listenAddr;
        bool                      connectEventPending = false;
        uint64_t                  nowMs               = 0;
        uint32_t                  sendCount           = 0;
        uint64_t                  droppedCount        = 0;
        ConnectionId              localConnId         = INVALID_CONNECTION_ID;
        std::deque<DelayedPacket> delayedInbox;
    };

} // namespace

TEST(PredictionCodecTest, RejectsInvalidEnumsAndMalformedPayloadsWithoutMutatingOut)
{
    ReplicatedEntityId        entity = 99;
    std::vector<InputCommand> cmds   = {{7, {1, 2}}};

    // Enum boundary: 0, Count, and out-of-range must fail and preserve caller output.
    const uint8_t zeroKind[]  = {0, 1, 2, 3, 4, 5, 6, 7, 8, 1};
    const uint8_t countKind[] = {static_cast<uint8_t>(PredictionMessage::Count), 1, 2, 3, 4, 5, 6, 7, 8, 1};
    const uint8_t highKind[]  = {255, 1, 2, 3, 4, 5, 6, 7, 8, 1};
    EXPECT_FALSE(PredictionCodec::ParseInputBundle(zeroKind, entity, cmds, 256));
    EXPECT_FALSE(PredictionCodec::ParseInputBundle(countKind, entity, cmds, 256));
    EXPECT_FALSE(PredictionCodec::ParseInputBundle(highKind, entity, cmds, 256));
    EXPECT_EQ(entity, 99u);
    ASSERT_EQ(cmds.size(), 1u);
    EXPECT_EQ(cmds[0].sequence, 7u);

    // AuthState enum boundary check.
    InputSequence            seq = 42;
    std::span<const uint8_t> state;
    EXPECT_FALSE(PredictionCodec::ParseAuthState(countKind, entity, seq, state));
    EXPECT_EQ(entity, 99u);
    EXPECT_EQ(seq, 42u);

    // Valid bundle round-trip + maxPayloadBytes enforcement.
    std::vector<uint8_t> wire;
    const std::vector<InputCommand> input = {{1, {10, 20, 30}}, {2, {40, 50, 60}}};
    ASSERT_TRUE(PredictionCodec::BuildInputBundle(555, input, wire));
    EXPECT_FALSE(PredictionCodec::ParseInputBundle(wire, entity, cmds, 2)); // payload len 3 > max 2
    EXPECT_EQ(entity, 99u);
    ASSERT_TRUE(PredictionCodec::ParseInputBundle(wire, entity, cmds, 64));
    EXPECT_EQ(entity, 555u);
    ASSERT_EQ(cmds.size(), 2u);
    EXPECT_EQ(cmds[0].sequence, 1u);
    EXPECT_EQ(cmds[1].sequence, 2u);
}

TEST(PredictionHostTest, OrderingDeduplicationAndSingleLossRecovery)
{
    LoopbackPair pair;
    ASSERT_TRUE(pair.ConnectAndSettle());

    PredictionConfig cfg;
    cfg.fixedDeltaSeconds    = 0.1;
    cfg.inputRedundancyCount = 4;
    cfg.maxInputsPerTick     = 8;

    PredictionHost serverPred(pair.server, cfg);
    serverPred.SetServer(true);
    PredictionHost clientPred(pair.client, cfg);

    KinematicActor serverActor;
    KinematicActor clientActor;
    const ReplicatedEntityId entityId = 1001;

    serverPred.RegisterServerEntity(entityId, pair.serverConn, &serverActor);
    clientPred.RegisterLocalPredictedEntity(entityId, &clientActor);

    NetworkSimulatorConfig lossSim;
    lossSim.enabled  = true;
    lossSim.dropRate = 0.5f;
    lossSim.seed     = 101u;
    pair.clientBackend.SetSimulator(lossSim);

    for (int i = 1; i <= 6; ++i) {
        const InputSequence seq = clientPred.SubmitLocalInput(entityId, pair.clientConn, EncodeMoveInput(10.0f, 0.0f));
        EXPECT_EQ(seq, static_cast<InputSequence>(i));
        pair.Pump();
        serverPred.StepServer(static_cast<double>(i) * cfg.fixedDeltaSeconds);
    }

    pair.clientBackend.SetSimulator(NetworkSimulatorConfig{});
    EXPECT_EQ(clientPred.SubmitLocalInput(entityId, pair.clientConn, EncodeMoveInput(10.0f, 0.0f)), 7u);
    pair.Pump();
    serverPred.StepServer(0.7);
    // Allow token bucket to drain any burst recovered after loss.
    serverPred.StepServer(0.8);

    EXPECT_EQ(serverPred.GetLastProcessedInput(entityId), 7u);
    EXPECT_EQ(serverActor.simSteps, 7u);
    EXPECT_GT(serverPred.GetStats().inputsDeduplicated, 0u);
    EXPECT_NEAR(serverActor.pos.x, 7.0f, 1e-4f);
    EXPECT_NEAR(clientActor.pos.x, 7.0f, 1e-4f);
}

TEST(PredictionHostTest, ImmediatePredictionReconciliationReplayAndVisualSmoothing)
{
    LoopbackPair pair;
    ASSERT_TRUE(pair.ConnectAndSettle());

    PredictionConfig cfg;
    cfg.fixedDeltaSeconds     = 0.1;
    cfg.inputRedundancyCount  = 4;
    cfg.snapThreshold         = 4.0f;
    cfg.smoothingTimeConstant = 0.1f;

    PredictionHost serverPred(pair.server, cfg);
    serverPred.SetServer(true);
    PredictionHost clientPred(pair.client, cfg);

    KinematicActor serverActor;
    serverActor.windX = -2.0f; // Server has crosswind client does not predict -> forces reconciliation.
    KinematicActor clientActor;

    const ReplicatedEntityId entityId = 2002;
    serverPred.RegisterServerEntity(entityId, pair.serverConn, &serverActor);
    clientPred.RegisterLocalPredictedEntity(entityId, &clientActor);

    // Client submits 3 inputs BEFORE pumping network -> immediate local prediction!
    EXPECT_EQ(clientPred.SubmitLocalInput(entityId, pair.clientConn, EncodeMoveInput(10.0f, 0.0f)), 1u);
    EXPECT_EQ(clientPred.SubmitLocalInput(entityId, pair.clientConn, EncodeMoveInput(10.0f, 0.0f)), 2u);
    EXPECT_NEAR(clientActor.pos.x, 2.0f, 1e-4f);
    EXPECT_NEAR(serverActor.pos.x, 0.0f, 1e-4f); // Server hasn't even received inputs yet.

    // Deliver inputs 1..2 to server, step server, then client submits input #3 before auth snapshot returns.
    pair.Pump();
    serverPred.StepServer(0.2);
    EXPECT_EQ(serverPred.GetLastProcessedInput(entityId), 2u);
    EXPECT_NEAR(serverActor.pos.x, 1.6f, 1e-4f); // (10 - 2) * 0.1 * 2 = 1.6

    EXPECT_EQ(clientPred.SubmitLocalInput(entityId, pair.clientConn, EncodeMoveInput(10.0f, 0.0f)), 3u);
    EXPECT_NEAR(clientActor.pos.x, 3.0f, 1e-4f);

    // Server sends authoritative state (lastProcessed = 2, pos = 1.6).
    ASSERT_EQ(serverPred.SendAuthoritativeState(entityId, pair.serverConn), NetResult::Ok);
    pair.Pump();

    // Client reconciled: reset to 1.6, replayed only pending input #3 (+1.0) => logical pos = 2.6!
    EXPECT_EQ(clientPred.GetLastAckedInput(entityId), 2u);
    EXPECT_EQ(clientPred.GetPendingInputCount(entityId), 1u);
    EXPECT_EQ(clientPred.GetStats().reconciliations, 1u);
    EXPECT_EQ(clientPred.GetStats().replayedInputs, 1u);
    EXPECT_NEAR(clientActor.pos.x, 2.6f, 1e-4f);

    // Visual offset absorbed the 0.4m correction so display position did not snap from 3.0 to 2.6.
    EXPECT_NEAR(clientPred.GetVisualOffset(entityId).x, 0.4f, 1e-4f);
    EXPECT_NEAR(clientPred.GetDisplayPosition(entityId).x, 3.0f, 1e-4f);

    // Visual smoothing decays display offset over time WITHOUT altering logical state!
    const float logicalBeforeSmooth = clientActor.pos.x;
    clientPred.UpdateVisualSmoothing(0.1);
    EXPECT_FLOAT_EQ(clientActor.pos.x, logicalBeforeSmooth);
    EXPECT_LT(clientPred.GetVisualOffset(entityId).x, 0.2f);
    EXPECT_GT(clientPred.GetVisualOffset(entityId).x, 0.05f);

    for (int i = 0; i < 10; ++i) {
        clientPred.UpdateVisualSmoothing(0.1);
    }
    EXPECT_FLOAT_EQ(clientActor.pos.x, logicalBeforeSmooth);
    EXPECT_FLOAT_EQ(clientPred.GetVisualOffset(entityId).x, 0.0f);
    EXPECT_NEAR(clientPred.GetDisplayPosition(entityId).x, 2.6f, 1e-4f);

    // Server teleport (> snapThreshold 4.0m) snaps immediately without visual lag.
    serverActor.pos.x = 50.0f;
    ASSERT_EQ(serverPred.SendAuthoritativeState(entityId, pair.serverConn), NetResult::Ok);
    pair.Pump();
    EXPECT_EQ(clientPred.GetStats().snapCorrections, 1u);
    EXPECT_FLOAT_EQ(clientPred.GetVisualOffset(entityId).x, 0.0f);
    EXPECT_NEAR(clientActor.pos.x, 51.0f, 1e-4f); // 50.0 + replayed input #3
}

TEST(PredictionHostTest, ReplayCapFallsBackToFullCorrection)
{
    LoopbackPair pair;
    ASSERT_TRUE(pair.ConnectAndSettle());

    PredictionConfig cfg;
    cfg.fixedDeltaSeconds = 0.1;
    cfg.maxReplayInputs   = 3;

    PredictionHost clientPred(pair.client, cfg);
    KinematicActor clientActor;
    const ReplicatedEntityId entityId = 3003;
    clientPred.RegisterLocalPredictedEntity(entityId, &clientActor);

    // Queue 5 unacknowledged inputs (> maxReplayInputs = 3).
    for (int i = 0; i < 5; ++i) {
        clientPred.SubmitLocalInput(entityId, pair.clientConn, EncodeMoveInput(10.0f, 0.0f));
    }
    EXPECT_EQ(clientPred.GetPendingInputCount(entityId), 5u);

    KinematicActor authActor;
    authActor.pos.x = 12.5f;
    std::vector<uint8_t> authBytes;
    authActor.CapturePredictedState(authBytes);

    // Authoritative snapshot acks input 1, leaving 4 pending (> maxReplayInputs 3) -> full reset!
    ASSERT_TRUE(clientPred.OnAuthoritativeSnapshot(entityId, 1, authBytes));
    EXPECT_EQ(clientPred.GetPendingInputCount(entityId), 0u);
    EXPECT_EQ(clientPred.GetStats().snapCorrections, 1u);
    EXPECT_EQ(clientPred.GetStats().replayedInputs, 0u);
    EXPECT_NEAR(clientActor.pos.x, 12.5f, 1e-4f);
    EXPECT_FLOAT_EQ(clientPred.GetVisualOffset(entityId).x, 0.0f);
}

TEST(PredictionHostTest, PredictedEntityBypassesInterpolationWhileRemoteIsInterpolated)
{
    PredictionConfig predCfg;
    predCfg.fixedDeltaSeconds = 0.05;

    const ReplicatedEntityId localId  = 10;
    const ReplicatedEntityId remoteId = 20;
    const ReplicationTypeId  typeId   = 1;

    KinematicActor serverLocal;
    KinematicActor serverRemote;
    KinematicActor clientLocal;
    KinematicActor clientRemote;

    double clientClock = 0.0;
    auto clockFn = [&]() { return clientClock; };

    ReplicationConfig replCfg;
    replCfg.tickRateHz = 20;

    LoopbackPair pair2;
    PredictionHost srvPred2(pair2.server, predCfg);
    srvPred2.SetServer(true);
    PredictionHost cliPred2(pair2.client, predCfg);

    PredictedReplicationRecord srvLocalRec2(localId, typeId, srvPred2, serverLocal);
    PredictedReplicationRecord srvRemoteRec2(remoteId, typeId, srvPred2, serverRemote);
    PredictedReplicationRecord cliLocalRec2(localId, typeId, cliPred2, clientLocal, clockFn);
    PredictedReplicationRecord cliRemoteRec2(remoteId, typeId, cliPred2, clientRemote, clockFn);

    SimpleReplicationSource srvSource2;
    srvSource2.AddRecord(&srvLocalRec2);
    srvSource2.AddRecord(&srvRemoteRec2);
    SimpleReplicationSource cliSource2;
    cliSource2.AddRecord(&cliLocalRec2);
    cliSource2.AddRecord(&cliRemoteRec2);

    ReplicationHost srvRepl2(pair2.server, srvSource2, replCfg);
    srvRepl2.SetServer(true);
    ReplicationHost cliRepl2(pair2.client, cliSource2, replCfg);

    ASSERT_TRUE(pair2.ConnectAndSettle());
    srvPred2.RegisterServerEntity(localId, pair2.serverConn, &serverLocal);
    cliPred2.RegisterLocalPredictedEntity(localId, &clientLocal);

    for (int tick = 1; tick <= 5; ++tick) {
        clientClock = static_cast<double>(tick) * 0.05;
        cliPred2.SubmitLocalInput(localId, pair2.clientConn, EncodeMoveInput(6.0f, 0.0f));
        pair2.Pump();

        srvPred2.StepServer(clientClock);
        serverRemote.pos.x = static_cast<float>(tick) * 1.5f;
        srvLocalRec2.MarkDirty();
        srvRemoteRec2.MarkDirty();

        srvRepl2.Update(0.05);
        pair2.Pump();
        cliRepl2.Update(0.05);
    }

    // Locally predicted entity: acked via authoritative replication snapshot, ZERO interpolation samples!
    EXPECT_EQ(cliPred2.GetLastAckedInput(localId), 5u);
    EXPECT_EQ(cliLocalRec2.RemoteSamplesApplied(), 0u);
    EXPECT_FALSE(cliLocalRec2.InterpolationBuffer().HasCurrent());
    EXPECT_NEAR(clientLocal.pos.x, serverLocal.pos.x, 1e-4f);

    // Remote entity: NEVER locally predicted, fed into adaptive interpolation buffer!
    EXPECT_FALSE(cliPred2.IsLocallyPredicted(remoteId));
    EXPECT_GE(cliRemoteRec2.RemoteSamplesApplied(), 4u);
    EXPECT_TRUE(cliRemoteRec2.InterpolationBuffer().HasPrevious());
    EXPECT_TRUE(cliRemoteRec2.InterpolationBuffer().HasCurrent());
    EXPECT_GE(cliRemoteRec2.InterpolationBuffer().RenderDelay(), 0.05);
}

TEST(PredictionHostTest, AntiSpeedHackValidationAndLagCompensationRewind)
{
    LoopbackPair pair;
    ASSERT_TRUE(pair.ConnectAndSettle());

    PredictionConfig cfg;
    cfg.fixedDeltaSeconds   = 0.1;
    cfg.maxInputsPerTick    = 2;
    cfg.rewindWindowSeconds = 0.35;

    PredictionHost serverPred(pair.server, cfg);
    serverPred.SetServer(true);
    PredictionHost clientPred(pair.client, cfg);

    KinematicActor serverActor;
    serverActor.maxSpeed = 5.0f; // Server clamps malicious 100 m/s input to 5 m/s.
    KinematicActor clientActor;
    const ReplicatedEntityId entityId = 4004;

    serverPred.RegisterServerEntity(entityId, pair.serverConn, &serverActor);
    clientPred.RegisterLocalPredictedEntity(entityId, &clientActor);

    // Client bursts 5 inputs with illegal speed 100 m/s.
    for (int i = 0; i < 5; ++i) {
        clientPred.SubmitLocalInput(entityId, pair.clientConn, EncodeMoveInput(100.0f, 0.0f));
    }
    pair.Pump();

    // Tick 1: initial burst credit allows up to maxInputsPerTick = 2 and clamps speed to 5 m/s.
    EXPECT_EQ(serverPred.StepServer(0.1), 2u);
    EXPECT_EQ(serverPred.GetLastProcessedInput(entityId), 2u);
    EXPECT_NEAR(serverActor.pos.x, 1.0f, 1e-4f); // 2 * 5.0 * 0.1

    // Tick 2..4: token bucket refills at 1 input per fixedDeltaSeconds, preventing sustained speed hack!
    EXPECT_EQ(serverPred.StepServer(0.2), 1u);
    EXPECT_NEAR(serverActor.pos.x, 1.5f, 1e-4f);

    EXPECT_EQ(serverPred.StepServer(0.3), 1u);
    EXPECT_NEAR(serverActor.pos.x, 2.0f, 1e-4f);

    EXPECT_EQ(serverPred.StepServer(0.4), 1u);
    EXPECT_NEAR(serverActor.pos.x, 2.5f, 1e-4f);

    // Lag compensation rewind interpolates accurately at t = 0.15s (halfway between 1.0 and 1.5).
    PredictionVec3 rewound;
    ASSERT_TRUE(serverPred.GetRewindHistory().SamplePositionAt(entityId, 0.15, rewound));
    EXPECT_NEAR(rewound.x, 1.25f, 1e-4f);

    // Forged far-future lookahead sequence must be rejected without freezing the entity.
    std::vector<uint8_t>            malicious;
    const std::vector<InputCommand> maliciousCmds = {{5u + 100000u, EncodeMoveInput(1.0f, 0.0f)}};
    ASSERT_TRUE(PredictionCodec::BuildInputBundle(entityId, maliciousCmds, malicious));
    ASSERT_EQ(pair.client.Send(pair.clientConn, PREDICTION_INPUT_CHANNEL, malicious, DeliveryMode::Unreliable),
              NetResult::Ok);
    pair.Pump();
    EXPECT_EQ(serverPred.StepServer(0.5), 0u);
    EXPECT_EQ(serverPred.GetLastProcessedInput(entityId), 5u);
    EXPECT_GE(serverPred.GetStats().inputsRejected, 1u);
}

TEST(PredictionHostTest, EndToEndLatencyJitterAndLossMatrix)
{
    SimulatedLinkTransport::LinkConfig linkCfg;
    linkCfg.oneWayLatencyMs = 45; // 90 ms RTT
    linkCfg.jitterMs        = 15;
    linkCfg.dropUnreliableN = 5;  // 20% unreliable packet loss

    SimulatedLinkTransport serverBackend(linkCfg);
    SimulatedLinkTransport clientBackend(linkCfg);
    serverBackend.SetPeer(&clientBackend);
    clientBackend.SetPeer(&serverBackend);

    NetworkHost serverHost(ServerHostConfig());
    serverHost.SetServer(true);
    serverHost.SetTokenCodec(ResumeTokenCodec(0xABCDEF123456ull));
    ASSERT_TRUE(serverHost.AttachTransport(NetworkRole::Server, &serverBackend));
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("127.0.0.1:41000")));

    NetworkHost clientHost(ClientHostConfig());
    ASSERT_TRUE(clientHost.AttachTransport(NetworkRole::Client, &clientBackend));

    ConnectionId serverConn = INVALID_CONNECTION_ID;
    ConnectionId clientConn = INVALID_CONNECTION_ID;
    serverHost.AddConnectObserver([&](ConnectionId id) { serverConn = id; });
    clientHost.AddConnectObserver([&](ConnectionId id) { clientConn = id; });

    PredictionConfig predCfg;
    predCfg.fixedDeltaSeconds     = 1.0 / 30.0;
    predCfg.inputRedundancyCount  = 5;
    predCfg.maxInputsPerTick      = 4;
    predCfg.snapThreshold         = 5.0f;
    predCfg.smoothingTimeConstant = 0.1f;

    PredictionHost serverPred(serverHost, predCfg);
    serverPred.SetServer(true);
    PredictionHost clientPred(clientHost, predCfg);

    const ReplicatedEntityId playerId = 777;
    const ReplicationTypeId  typeId   = 1;

    KinematicActor serverPlayer;
    serverPlayer.wallMaxX = 12.0f; // Server wall forces reconciliation mid-run.
    KinematicActor clientPlayer;

    double simTimeSec = 0.0;
    auto clockFn = [&]() { return simTimeSec; };

    PredictedReplicationRecord srvRec(playerId, typeId, serverPred, serverPlayer);
    PredictedReplicationRecord cliRec(playerId, typeId, clientPred, clientPlayer, clockFn);

    SimpleReplicationSource srvSource;
    srvSource.AddRecord(&srvRec);
    SimpleReplicationSource cliSource;
    cliSource.AddRecord(&cliRec);

    ReplicationConfig replCfg;
    replCfg.tickRateHz = 30;
    ReplicationHost serverRepl(serverHost, srvSource, replCfg);
    serverRepl.SetServer(true);
    ReplicationHost clientRepl(clientHost, cliSource, replCfg);

    clientHost.Connect(NetworkAddress::Parse("127.0.0.1:41000"));

    // Settle connection handshake (including Hello/HelloAck) under 90ms RTT.
    uint64_t nowMs = 0;
    for (int i = 0; i < 30 && (!IsValid(serverConn) || !IsValid(clientConn) ||
                               !serverHost.IsAuthenticated(serverConn) || !clientHost.IsAuthenticated(clientConn));
         ++i) {
        nowMs += 20;
        serverBackend.SetTimeMs(nowMs);
        clientBackend.SetTimeMs(nowMs);
        serverHost.Update();
        clientHost.Update();
    }
    ASSERT_TRUE(IsValid(serverConn));
    ASSERT_TRUE(IsValid(clientConn));
    ASSERT_TRUE(serverHost.IsAuthenticated(serverConn));

    serverPred.RegisterServerEntity(playerId, serverConn, &serverPlayer);
    clientPred.RegisterLocalPredictedEntity(playerId, &clientPlayer);

    // Run 60 ticks of active movement + 30 ticks of settle under latency/jitter/20% loss.
    const double dt = predCfg.fixedDeltaSeconds;
    for (int tick = 1; tick <= 90; ++tick) {
        nowMs += 33;
        simTimeSec = static_cast<double>(nowMs) / 1000.0;
        serverBackend.SetTimeMs(nowMs);
        clientBackend.SetTimeMs(nowMs);

        const float vx = tick <= 60 ? 8.0f : 0.0f;
        clientPred.SubmitLocalInput(playerId, clientConn, EncodeMoveInput(vx, 2.0f));

        serverHost.Update();
        clientHost.Update();

        if (serverPred.StepServer(simTimeSec) > 0u) {
            srvRec.MarkDirty();
        }
        serverRepl.Update(dt);

        serverHost.Update();
        clientHost.Update();
        clientRepl.Update(dt);
        clientPred.UpdateVisualSmoothing(dt);
    }

    // Allow in-flight packets to drain while flushing any unacknowledged tail inputs.
    for (int i = 0; i < 25; ++i) {
        nowMs += 33;
        simTimeSec = static_cast<double>(nowMs) / 1000.0;
        serverBackend.SetTimeMs(nowMs);
        clientBackend.SetTimeMs(nowMs);
        if (clientPred.GetPendingInputCount(playerId) > 0u) {
            clientPred.FlushPendingInputs(playerId, clientConn);
        }
        serverHost.Update();
        clientHost.Update();
        if (serverPred.StepServer(simTimeSec) > 0u) {
            srvRec.MarkDirty();
        }
        serverRepl.Update(dt);
        clientRepl.Update(dt);
        clientPred.UpdateVisualSmoothing(dt);
    }

    EXPECT_GT(clientBackend.GetDroppedCount(), 5u);
    EXPECT_GT(serverBackend.GetDroppedCount(), 5u);
    EXPECT_GT(clientPred.GetStats().reconciliations, 0u);
    EXPECT_EQ(clientPred.GetStats().snapCorrections, 0u); // Smooth convergence without snaps!
    EXPECT_NEAR(serverPlayer.pos.x, 12.0f, 1e-3f);
    EXPECT_NEAR(clientPlayer.pos.x, serverPlayer.pos.x, 1e-3f);
    EXPECT_NEAR(clientPlayer.pos.z, serverPlayer.pos.z, 1e-2f);
    EXPECT_NEAR(clientPred.GetDisplayPosition(playerId).x, clientPlayer.pos.x, 0.05f);
}

TEST(LagCompensationTest, RewoundRaycastAndSphereOverlapHitHistoricalPoseAndClampWindow)
{
    LagCompensationSystem lagComp(0.25);

    LagCompVolume sphereVol;
    sphereVol.shape  = LagCompVolume::Shape::Sphere;
    sphereVol.radius = 0.5f;
    lagComp.RegisterEntity(100, sphereVol);

    LagCompVolume aabbVol;
    aabbVol.shape       = LagCompVolume::Shape::Aabb;
    aabbVol.halfExtents = {0.5f, 1.0f, 0.5f};
    lagComp.RegisterEntity(200, aabbVol);

    // Entity 100 moves along +X from 0 to 10 between t=0.0 and t=0.1.
    lagComp.RecordPose(100, 0.00, {0.0f, 0.0f, 0.0f});
    lagComp.RecordPose(100, 0.10, {10.0f, 0.0f, 0.0f});

    // Entity 200 moves along +X from 20 to 30 between t=0.0 and t=0.1.
    lagComp.RecordPose(200, 0.00, {20.0f, 0.0f, 0.0f});
    lagComp.RecordPose(200, 0.10, {30.0f, 0.0f, 0.0f});

    // Rewind timestamp computation: 100ms RTT + 0.0s interp => 0.05s rewind.
    EXPECT_NEAR(lagComp.ComputeRewindTime(0.10, 100, 0.0), 0.05, 1e-6);
    // Malicious 5000ms RTT claim is clamped to maxWindow (0.25s).
    EXPECT_NEAR(lagComp.ComputeRewindTime(1.00, 5000, 0.1), 0.75, 1e-6);

    // Ray aimed at x=5 along +Z: misses current pose (t=0.10, x=10), hits rewound pose (t=0.05, x=5).
    LagCompHit hit;
    EXPECT_FALSE(lagComp.RaycastRewound({5.0f, 0.0f, -5.0f}, {0.0f, 0.0f, 1.0f}, 20.0f, 0.10, 0, hit));
    ASSERT_TRUE(lagComp.RaycastRewound({5.0f, 0.0f, -5.0f}, {0.0f, 0.0f, 1.0f}, 20.0f, 0.05, 0, hit));
    EXPECT_EQ(hit.entity, 100u);
    EXPECT_NEAR(hit.rewoundCenter.x, 5.0f, 1e-4f);
    EXPECT_NEAR(hit.distance, 4.5f, 1e-4f);

    // Ray aimed at entity 200's rewound AABB at t=0.05 (x=25).
    ASSERT_TRUE(lagComp.RaycastRewound({25.0f, 0.5f, -5.0f}, {0.0f, 0.0f, 1.0f}, 20.0f, 0.05, 0, hit));
    EXPECT_EQ(hit.entity, 200u);
    EXPECT_NEAR(hit.rewoundCenter.x, 25.0f, 1e-4f);

    // Excluded shooter entity is skipped.
    EXPECT_FALSE(lagComp.RaycastRewound({25.0f, 0.5f, -5.0f}, {0.0f, 0.0f, 1.0f}, 20.0f, 0.05, 200, hit));

    // Sphere overlap at historical position hits entity 100.
    std::vector<LagCompHit> overlaps;
    EXPECT_EQ(lagComp.SphereOverlapRewound({5.2f, 0.0f, 0.0f}, 0.4f, 0.05, 0, overlaps), 1u);
    ASSERT_EQ(overlaps.size(), 1u);
    EXPECT_EQ(overlaps[0].entity, 100u);

    // Ray starting inside sphere must return immediate hit at distance == 0 (matching AABB semantics).
    LagCompHit insideHit;
    ASSERT_TRUE(lagComp.RaycastRewound({5.1f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 0.05, 0, insideHit));
    EXPECT_EQ(insideHit.entity, 100u);
    EXPECT_FLOAT_EQ(insideHit.distance, 0.0f);
}

TEST(PredictionHostTest, FailedAuthoritativeRestorePreservesAckAndPendingHistory)
{
    LoopbackPair pair;
    ASSERT_TRUE(pair.ConnectAndSettle());

    PredictionHost clientPred(pair.client);
    clientPred.SetServer(false);

    KinematicActor entity;
    clientPred.RegisterLocalPredictedEntity(77, &entity);
    const std::vector<uint8_t> moveRight = EncodeMoveInput(1.0f, 0.0f);
    ASSERT_EQ(clientPred.SubmitLocalInput(77, pair.clientConn, moveRight), 1u);
    ASSERT_EQ(clientPred.SubmitLocalInput(77, pair.clientConn, moveRight), 2u);
    ASSERT_EQ(clientPred.GetPendingInputCount(77), 2u);
    ASSERT_EQ(clientPred.GetLastAckedInput(77), 0u);

    // Corrupted authoritative state fails RestorePredictedState -> must NOT mutate lastAcked or trim history.
    const uint8_t badState[3] = {0xFF, 0xFE, 0xFD};
    EXPECT_FALSE(clientPred.OnAuthoritativeSnapshot(77, 1u, badState));
    EXPECT_EQ(clientPred.GetLastAckedInput(77), 0u);
    EXPECT_EQ(clientPred.GetPendingInputCount(77), 2u);
}

TEST(LagCompensationTest, SharedPredictionRewindHistoryAvoidsDoubleRecording)
{
    LoopbackPair pair;
    ASSERT_TRUE(pair.ConnectAndSettle());

    PredictionConfig cfg;
    cfg.fixedDeltaSeconds   = 0.1;
    cfg.rewindWindowSeconds = 0.5;
    PredictionHost serverPred(pair.server, cfg);
    serverPred.SetServer(true);

    KinematicActor serverActor;
    serverPred.RegisterServerEntity(300, pair.serverConn, &serverActor);

    // Step server at t=0.0 (x=0) and t=0.1 (x=10) without any manual LagCompensationSystem::RecordPose calls.
    serverActor.pos = {0.0f, 0.0f, 0.0f};
    serverPred.StepServer(0.0);
    serverActor.pos = {10.0f, 0.0f, 0.0f};
    serverPred.StepServer(0.1);

    LagCompensationSystem lagComp(&serverPred.GetRewindHistory());
    LagCompVolume vol;
    vol.shape  = LagCompVolume::Shape::Sphere;
    vol.radius = 0.5f;
    lagComp.RegisterEntity(300, vol);

    LagCompHit hit;
    ASSERT_TRUE(lagComp.RaycastRewound({5.0f, 0.0f, -5.0f}, {0.0f, 0.0f, 1.0f}, 20.0f, 0.05, 0, hit));
    EXPECT_EQ(hit.entity, 300u);
    EXPECT_NEAR(hit.rewoundCenter.x, 5.0f, 1e-4f);
}

TEST(LagCompensationTest, RewindHistoryHandlesDuplicateTimestampAndRejectsNaN)
{
    RewindHistoryBuffer history(0.5);
    history.Record(1, 0.0, {0.0f, 0.0f, 0.0f});
    history.Record(1, 0.0, {2.0f, 0.0f, 0.0f}); // duplicate timestamp overwrites latest
    history.Record(1, 0.4, {10.0f, 0.0f, 0.0f});
    history.Record(1, 0.8, {20.0f, 0.0f, 0.0f}); // cutoff = 0.3; retains 0.0 left bracket!

    PredictionVec3 sampled;
    ASSERT_TRUE(history.SamplePositionAt(1, 0.3, sampled));
    EXPECT_NEAR(sampled.x, 8.0f, 1e-3f);

    LagCompensationSystem lagComp(&history);
    LagCompVolume         vol;
    vol.shape       = LagCompVolume::Shape::Aabb;
    vol.halfExtents = {-1.0f, 1.0f, 1.0f}; // negative extent must clamp to 0
    lagComp.RegisterEntity(1, vol);

    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    LagCompHit  hit;
    EXPECT_FALSE(lagComp.RaycastRewound({nanVal, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 10.0f, 0.3, 0, hit));
    EXPECT_FALSE(lagComp.RaycastRewound({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 10.0f, 0.3, 0, hit));
    std::vector<LagCompHit> overlaps;
    EXPECT_EQ(lagComp.SphereOverlapRewound({nanVal, 0.0f, 0.0f}, 1.0f, 0.3, 0, overlaps), 0u);
}
