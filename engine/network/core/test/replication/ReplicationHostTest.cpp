//
// Created on 2026/09/25.
//

#include <network/LoopbackTransport.h>
#include <network/NetworkHost.h>
#include <network/replication/ReplicationHost.h>

#include <core/async/ThreadPool.h>

#include <chrono>
#include <gtest/gtest.h>
#include <memory>
#include <thread>

using namespace sky::net;

namespace {

    struct MockRecord : public IReplicationRecord {
        ReplicatedEntityId   entity = 0;
        ReplicationTypeId    type   = 0;
        std::vector<uint8_t> state;

        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return type; }
        void               Encode(std::vector<uint8_t> &out) const override { out = state; }
        FieldMask          DirtyMask() const override { return 0; }
        void               Apply(std::span<const uint8_t> data) override { state.assign(data.begin(), data.end()); }
    };

    struct MockSource : public IReplicationSource {
        std::vector<std::unique_ptr<MockRecord>> storage;
        std::vector<MockRecord *>                records;

        MockRecord *Add(ReplicatedEntityId entity, ReplicationTypeId type, std::vector<uint8_t> state)
        {
            auto record    = std::make_unique<MockRecord>();
            record->entity = entity;
            record->type   = type;
            record->state  = std::move(state);
            auto *ptr      = record.get();
            records.push_back(ptr);
            storage.push_back(std::move(record));
            return ptr;
        }

        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override
        {
            for (auto *record : records) {
                fn(*record);
            }
        }

        IReplicationRecord *CreateReplica(ReplicatedEntityId entity, ReplicationTypeId type) override
        {
            return Add(entity, type, {});
        }

        bool DestroyReplica(ReplicatedEntityId entity, ReplicationTypeId type) override
        {
            for (auto it = records.begin(); it != records.end(); ++it) {
                if ((*it)->entity == entity && (*it)->type == type) {
                    records.erase(it);
                    break;
                }
            }
            return true;
        }

        MockRecord *FindReplica(ReplicatedEntityId entity, ReplicationTypeId type) override
        {
            for (auto *record : records) {
                if (record->entity == entity && record->type == type) {
                    return record;
                }
            }
            return nullptr;
        }
    };

} // namespace

TEST(ReplicationHostTest, EndToEndSnapshotOverLoopback)
{
    LoopbackHub       hub;
    LoopbackTransport serverBackend(hub);
    LoopbackTransport clientBackend(hub);
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig serverConfig;
    serverConfig.role = NetworkRole::Server;
    NetworkHost serverHost(serverConfig);
    serverHost.SetServer(true);
    serverHost.AttachTransport(NetworkRole::Server, &serverBackend);
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("loopback:9100")));

    NetworkHostConfig clientConfig;
    clientConfig.role = NetworkRole::Client;
    NetworkHost clientHost(clientConfig);
    clientHost.AttachTransport(NetworkRole::Client, &clientBackend);

    MockSource serverSource;
    MockSource clientSource;
    serverSource.Add(1, 100, {5});
    serverSource.Add(2, 100, {9});

    ReplicationConfig config;
    config.tickRateHz = 30;

    ReplicationHost serverReplication(serverHost, serverSource, config);
    serverReplication.SetServer(true);
    ReplicationHost clientReplication(clientHost, clientSource, config);

    clientHost.Connect(NetworkAddress::Parse("loopback:9100"));

    MockRecord *replica  = nullptr;
    const auto  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        clientHost.Update();
        serverHost.Update();
        serverReplication.Update(1.0 / 60.0);
        clientReplication.Update(1.0 / 60.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));

        replica = clientSource.FindReplica(1, 100);
        if (replica != nullptr) {
            break;
        }
    }

    ASSERT_NE(replica, nullptr);
    ASSERT_EQ(replica->state.size(), 1u);
    EXPECT_EQ(replica->state[0], 5);
    EXPECT_NE(clientSource.FindReplica(2, 100), nullptr);
}

TEST(ReplicationHostTest, TickAdvancesWhileWorldPaused)
{
    NetworkHostConfig config;
    config.role = NetworkRole::Server;
    NetworkHost host(config);
    host.SetServer(true);

    MockSource        source;
    ReplicationConfig replicationConfig;
    replicationConfig.tickRateHz = 30;

    ReplicationHost replication(host, source, replicationConfig);
    replication.SetServer(true);

    for (int i = 0; i < 10; ++i) {
        replication.Update(1.0 / 60.0);
    }
    EXPECT_GT(replication.TotalTicks(), 0u);
}

TEST(ReplicationHostTest, SpawnEventDeliveredDespiteSnapshotLoss)
{
    LoopbackHub       hub;
    LoopbackTransport serverBackend(hub);
    LoopbackTransport clientBackend(hub);
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkSimulatorConfig lossSim;
    lossSim.enabled  = true;
    lossSim.dropRate = 0.5f;
    lossSim.seed     = 42u;
    serverBackend.SetSimulator(lossSim);

    NetworkHostConfig serverConfig;
    serverConfig.role = NetworkRole::Server;
    NetworkHost serverHost(serverConfig);
    serverHost.SetServer(true);
    serverHost.AttachTransport(NetworkRole::Server, &serverBackend);
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("loopback:9200")));

    NetworkHostConfig clientConfig;
    clientConfig.role = NetworkRole::Client;
    NetworkHost clientHost(clientConfig);
    clientHost.AttachTransport(NetworkRole::Client, &clientBackend);

    MockSource serverSource;
    MockSource clientSource;
    serverSource.Add(42, 100, {7});

    ReplicationConfig config;
    ReplicationHost   serverReplication(serverHost, serverSource, config);
    serverReplication.SetServer(true);
    ReplicationHost clientReplication(clientHost, clientSource, config);

    clientHost.Connect(NetworkAddress::Parse("loopback:9200"));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline && serverReplication.ConnectionCount() == 0) {
        clientHost.Update();
        serverHost.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(serverReplication.ConnectionCount(), 1u);

    serverReplication.BroadcastSpawn(42, 100);

    MockRecord *replica = nullptr;
    while (std::chrono::steady_clock::now() < deadline) {
        clientHost.Update();
        serverHost.Update();
        serverReplication.Update(1.0 / 60.0);
        clientReplication.Update(1.0 / 60.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        replica = clientSource.FindReplica(42, 100);
        if (replica != nullptr) {
            break;
        }
    }
    ASSERT_NE(replica, nullptr);
    EXPECT_EQ(replica->state.size(), 1u);
    EXPECT_EQ(replica->state[0], 7);

    serverReplication.BroadcastDespawn(42, 100);
    bool       removed         = false;
    const auto despawnDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < despawnDeadline) {
        clientHost.Update();
        serverHost.Update();
        serverReplication.Update(1.0 / 60.0);
        clientReplication.Update(1.0 / 60.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (clientSource.FindReplica(42, 100) == nullptr) {
            removed = true;
            break;
        }
    }
    EXPECT_TRUE(removed);
}

TEST(ReplicationHostTest, DormantTicksDoNotTriggerFalseGapAndCoexistWithCustomChannel)
{
    LoopbackHub       hub;
    LoopbackTransport serverBackend(hub);
    LoopbackTransport clientBackend(hub);
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig serverConfig;
    serverConfig.role = NetworkRole::Server;
    NetworkHost serverHost(serverConfig);
    serverHost.SetServer(true);
    serverHost.AttachTransport(NetworkRole::Server, &serverBackend);
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("loopback:9250")));

    NetworkHostConfig clientConfig;
    clientConfig.role = NetworkRole::Client;
    NetworkHost clientHost(clientConfig);
    clientHost.AttachTransport(NetworkRole::Client, &clientBackend);

    std::vector<uint8_t> customReceived;
    ASSERT_EQ(serverHost.RegisterChannelHandler(
                  CHANNEL_USER_BASE, [&](ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t> payload) {
                      customReceived.assign(payload.begin(), payload.end());
                  }),
              NetResult::Ok);

    MockSource  serverSource;
    MockSource  clientSource;
    auto       *serverRecord = serverSource.Add(7, 100, {1});

    ReplicationConfig config;
    config.tickRateHz          = 30;
    config.baselineRepairTicks = 60;

    auto serverReplication = std::make_unique<ReplicationHost>(serverHost, serverSource, config);
    serverReplication->SetServer(true);
    auto clientReplication = std::make_unique<ReplicationHost>(clientHost, clientSource, config);

    const ConnectionId clientConn = clientHost.Connect(NetworkAddress::Parse("loopback:9250"));

    auto pumpTick = [&]() {
        clientHost.Update();
        serverHost.Update();
        serverReplication->Update(1.0 / 30.0);
        clientReplication->Update(1.0 / 30.0);
        clientHost.Update();
        serverHost.Update();
    };

    for (int i = 0; i < 6; ++i) {
        pumpTick();
    }
    ASSERT_NE(clientSource.FindReplica(7, 100), nullptr);
    EXPECT_EQ(clientSource.FindReplica(7, 100)->state[0], 1u);
    const SnapshotSequence seqBeforeIdle = clientReplication->LastAppliedSequence();
    EXPECT_EQ(seqBeforeIdle, 1u);

    for (int i = 0; i < 10; ++i) {
        pumpTick();
    }
    EXPECT_EQ(clientReplication->LastAppliedSequence(), seqBeforeIdle);

    serverRecord->state = {42};
    pumpTick();
    EXPECT_EQ(clientReplication->LastAppliedSequence(), seqBeforeIdle + 1u);
    EXPECT_EQ(clientSource.FindReplica(7, 100)->state[0], 42u);

    const uint8_t customByte = 0xAB;
    ASSERT_EQ(clientHost.Send(clientConn, CHANNEL_USER_BASE, std::span<const uint8_t>(&customByte, 1),
                              DeliveryMode::ReliableOrdered),
              NetResult::Ok);
    clientHost.Update();
    serverHost.Update();
    ASSERT_EQ(customReceived.size(), 1u);
    EXPECT_EQ(customReceived[0], 0xAB);

    serverReplication.reset();
    clientReplication.reset();
    clientHost.Disconnect(clientConn, DisconnectReason::LocalClose);
    clientHost.Update();
    serverHost.Update();
}

TEST(ReplicationHostTest, ReliableOnlyTransportFallsBackCleanlyForSnapshotsAndReconnectResetsSeq)
{
    LoopbackHub     hub;
    TransportConfig reliableOnly;
    reliableOnly.hub               = &hub;
    reliableOnly.supportUnreliable = false;

    LoopbackTransport serverBackend(reliableOnly);
    LoopbackTransport clientBackend(reliableOnly);
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost serverHost(srvCfg);
    serverHost.SetServer(true);
    serverHost.AttachTransport(NetworkRole::Server, &serverBackend);
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("loopback:9260")));

    NetworkHostConfig cliCfg;
    cliCfg.role = NetworkRole::Client;
    NetworkHost clientHost(cliCfg);
    clientHost.AttachTransport(NetworkRole::Client, &clientBackend);

    MockSource serverSource;
    MockSource clientSource;
    auto      *rec = serverSource.Add(1, 100, {10});

    ReplicationConfig replCfg;
    replCfg.tickRateHz = 30;
    ReplicationHost serverRepl(serverHost, serverSource, replCfg);
    serverRepl.SetServer(true);
    ReplicationHost clientRepl(clientHost, clientSource, replCfg);

    ConnectionId conn = clientHost.Connect(NetworkAddress::Parse("loopback:9260"));
    for (int i = 0; i < 6; ++i) {
        clientHost.Update();
        serverHost.Update();
        serverRepl.Update(1.0 / 30.0);
        clientRepl.Update(1.0 / 30.0);
    }
    ASSERT_NE(clientSource.FindReplica(1, 100), nullptr);
    EXPECT_EQ(clientSource.FindReplica(1, 100)->state[0], 10u);

    // Advance sequence to 3, then disconnect and reconnect to a brand new server starting at seq 1.
    for (uint8_t v = 11; v <= 13; ++v) {
        rec->state[0] = v;
        serverRepl.Update(1.0 / 30.0);
        clientHost.Update();
        serverHost.Update();
        clientRepl.Update(1.0 / 30.0);
    }
    EXPECT_GE(clientRepl.LastAppliedSequence(), 3u);

    clientHost.Disconnect(conn, DisconnectReason::LocalClose);
    clientHost.Update();
    serverHost.Update();
    EXPECT_EQ(clientRepl.LastAppliedSequence(), 0u);

    // New server starting from sequence 1 must be accepted immediately.
    LoopbackTransport serverBackend2(reliableOnly);
    ASSERT_TRUE(serverBackend2.Init());
    NetworkHost serverHost2(srvCfg);
    serverHost2.SetServer(true);
    serverHost2.AttachTransport(NetworkRole::Server, &serverBackend2);
    ASSERT_TRUE(serverHost2.Listen(NetworkAddress::Parse("loopback:9261")));

    MockSource serverSource2;
    serverSource2.Add(1, 100, {99});
    ReplicationHost serverRepl2(serverHost2, serverSource2, replCfg);
    serverRepl2.SetServer(true);

    clientHost.Connect(NetworkAddress::Parse("loopback:9261"));
    for (int i = 0; i < 6; ++i) {
        clientHost.Update();
        serverHost2.Update();
        serverRepl2.Update(1.0 / 30.0);
        clientRepl.Update(1.0 / 30.0);
    }
    ASSERT_NE(clientSource.FindReplica(1, 100), nullptr);
    EXPECT_EQ(clientSource.FindReplica(1, 100)->state[0], 99u);
    EXPECT_EQ(clientRepl.LastAppliedSequence(), 1u);
}

TEST(ReplicationHostTest, AoIExitDespawnsReplicaAndReentryRestoresIt)
{
    LoopbackHub       hub;
    LoopbackTransport serverBackend(hub);
    LoopbackTransport clientBackend(hub);
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost serverHost(srvCfg);
    serverHost.SetServer(true);
    serverHost.AttachTransport(NetworkRole::Server, &serverBackend);
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("loopback:9270")));

    NetworkHostConfig cliCfg;
    cliCfg.role = NetworkRole::Client;
    NetworkHost clientHost(cliCfg);
    clientHost.AttachTransport(NetworkRole::Client, &clientBackend);

    MockSource               serverSource;
    MockSource               clientSource;
    UniformGridInterestIndex spatial(20.0f);
    serverSource.Add(55, 100, {77});
    spatial.Upsert(55, SpatialPosition{5.0f, 0.0f, 0.0f});

    ReplicationConfig replCfg;
    replCfg.tickRateHz = 30;
    ReplicationHost serverRepl(serverHost, serverSource, replCfg);
    serverRepl.SetServer(true);
    serverRepl.SetSpatialIndex(&spatial);
    ReplicationHost clientRepl(clientHost, clientSource, replCfg);

    clientHost.Connect(NetworkAddress::Parse("loopback:9270"));
    for (int i = 0; i < 4; ++i) {
        clientHost.Update();
        serverHost.Update();
    }
    ASSERT_EQ(serverRepl.ConnectionCount(), 1u);
    const ConnectionId srvConn = serverRepl.GetConnections()[0];
    serverRepl.SetViewerInterest(srvConn, ViewerInterest{SpatialPosition{0.0f, 0.0f, 0.0f}, 20.0f, 30.0f});

    for (int i = 0; i < 3; ++i) {
        serverRepl.Update(1.0 / 30.0);
        clientHost.Update();
        serverHost.Update();
        clientRepl.Update(1.0 / 30.0);
    }
    ASSERT_NE(clientSource.FindReplica(55, 100), nullptr);
    EXPECT_EQ(clientSource.FindReplica(55, 100)->state[0], 77u);

    // Move entity far beyond exitRadius -> client must receive automatic Despawn.
    spatial.Upsert(55, SpatialPosition{500.0f, 0.0f, 0.0f});
    for (int i = 0; i < 4; ++i) {
        serverRepl.Update(1.0 / 30.0);
        clientHost.Update();
        serverHost.Update();
        clientRepl.Update(1.0 / 30.0);
    }
    EXPECT_EQ(clientSource.FindReplica(55, 100), nullptr);

    // Move entity back inside enterRadius -> client receives full state again even if unchanged.
    spatial.Upsert(55, SpatialPosition{4.0f, 0.0f, 0.0f});
    for (int i = 0; i < 4; ++i) {
        serverRepl.Update(1.0 / 30.0);
        clientHost.Update();
        serverHost.Update();
        clientRepl.Update(1.0 / 30.0);
    }
    ASSERT_NE(clientSource.FindReplica(55, 100), nullptr);
    EXPECT_EQ(clientSource.FindReplica(55, 100)->state[0], 77u);
}

TEST(ReplicationHostTest, ParallelStage2WithThreadPoolDeliversDeterministicAoIState)
{
    LoopbackHub       hub;
    LoopbackTransport serverBackend(hub);
    ASSERT_TRUE(serverBackend.Init());

    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost serverHost(srvCfg);
    serverHost.SetServer(true);
    serverHost.AttachTransport(NetworkRole::Server, &serverBackend);
    ASSERT_TRUE(serverHost.Start());
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("127.0.0.1:42010"), 32));

    MockSource               serverSource;
    UniformGridInterestIndex spatial(20.0f);
    for (ReplicatedEntityId e = 1; e <= 20; ++e) {
        serverSource.Add(e, 100, {static_cast<uint8_t>(e), 1u});
        spatial.Upsert(e, SpatialPosition{e <= 10 ? static_cast<float>(e) : 500.0f, 0.0f, 0.0f});
    }

    ReplicationConfig replCfg;
    replCfg.tickRateHz = 30;
    ReplicationHost serverRepl(serverHost, serverSource, replCfg);
    serverRepl.SetServer(true);
    serverRepl.SetSpatialIndex(&spatial);

    sky::ThreadPool pool(4);
    serverRepl.SetWorkerPool(&pool, 4);

    constexpr size_t CLIENT_COUNT = 12;
    struct ClientPeer {
        std::unique_ptr<LoopbackTransport> backend;
        std::unique_ptr<NetworkHost>       host;
        std::unique_ptr<MockSource>        source;
        std::unique_ptr<ReplicationHost>   repl;
    };
    std::vector<ClientPeer> peers;
    peers.reserve(CLIENT_COUNT);
    for (size_t i = 0; i < CLIENT_COUNT; ++i) {
        ClientPeer peer;
        peer.backend = std::make_unique<LoopbackTransport>(hub);
        ASSERT_TRUE(peer.backend->Init());
        NetworkHostConfig cliCfg;
        cliCfg.role = NetworkRole::Client;
        peer.host   = std::make_unique<NetworkHost>(cliCfg);
        peer.host->AttachTransport(NetworkRole::Client, peer.backend.get());
        ASSERT_TRUE(peer.host->Start());
        peer.source = std::make_unique<MockSource>();
        peer.repl   = std::make_unique<ReplicationHost>(*peer.host, *peer.source, replCfg);
        peer.repl->SetServer(false);
        ASSERT_TRUE(IsValid(peer.host->Connect(NetworkAddress::Parse("127.0.0.1:42010"))));
        peers.push_back(std::move(peer));
    }

    for (int i = 0; i < 6; ++i) {
        serverHost.Update();
        for (auto &p : peers) {
            p.host->Update();
        }
    }
    const auto conns = serverRepl.GetConnections();
    ASSERT_EQ(conns.size(), CLIENT_COUNT);
    for (size_t i = 0; i < conns.size(); ++i) {
        const float vx = (i % 2 == 0) ? 5.0f : 500.0f;
        serverRepl.SetViewerInterest(conns[i], ViewerInterest{SpatialPosition{vx, 0.0f, 0.0f}, 30.0f, 40.0f});
    }

    for (int tick = 0; tick < 3; ++tick) {
        if (tick == 1) {
            for (auto *rec : serverSource.records) {
                rec->state[1] = 99u;
            }
        }
        serverHost.Update();
        serverRepl.Update(1.0 / 30.0);
        for (auto &p : peers) {
            p.host->Update();
            p.repl->Update(1.0 / 30.0);
        }
    }

    size_t nearClients = 0;
    size_t farClients  = 0;
    for (auto &p : peers) {
        EXPECT_EQ(p.source->records.size(), 10u);
        if (p.source->FindReplica(1, 100) != nullptr) {
            ++nearClients;
            auto *r = static_cast<MockRecord *>(p.source->FindReplica(1, 100));
            EXPECT_EQ(r->state[1], 99u);
            EXPECT_EQ(p.source->FindReplica(20, 100), nullptr);
        } else {
            ++farClients;
            auto *r = static_cast<MockRecord *>(p.source->FindReplica(20, 100));
            ASSERT_NE(r, nullptr);
            EXPECT_EQ(r->state[1], 99u);
            EXPECT_EQ(p.source->FindReplica(1, 100), nullptr);
        }
    }
    EXPECT_EQ(nearClients, CLIENT_COUNT / 2);
    EXPECT_EQ(farClients, CLIENT_COUNT / 2);
}

TEST(ReplicationHostTest, SoakParallelMultiClientLossReconnectAndKeyRotation)
{
    LoopbackHub       hub;
    LoopbackTransport serverBackend(hub);
    ASSERT_TRUE(serverBackend.Init());

    ResumeKeyRing ring;
    ASSERT_TRUE(ring.AddKey(1, ResumeKeyRing::DeriveKeyFromSeed(0x1111111111111111ull), 0, true));

    NetworkHostConfig srvCfg;
    srvCfg.role = NetworkRole::Server;
    NetworkHost serverHost(srvCfg);
    serverHost.SetServer(true);
    ASSERT_TRUE(serverHost.SetKeyRing(ring));
    ASSERT_TRUE(serverHost.AttachTransport(NetworkRole::Server, &serverBackend));
    ASSERT_TRUE(serverHost.Start());
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("127.0.0.1:42015"), 64));

    MockSource               serverSource;
    UniformGridInterestIndex spatial(25.0f);
    for (ReplicatedEntityId e = 1; e <= 30; ++e) {
        serverSource.Add(e, 100, {static_cast<uint8_t>(e), 0u, 0u, 0u});
        spatial.Upsert(e, SpatialPosition{static_cast<float>(e) * 2.0f, 0.0f, 0.0f});
    }

    ReplicationConfig replCfg;
    replCfg.tickRateHz            = 30;
    replCfg.pendingSnapshotWindow = 16;
    replCfg.enableCompression     = true;
    ReplicationHost serverRepl(serverHost, serverSource, replCfg);
    serverRepl.SetServer(true);
    serverRepl.SetSpatialIndex(&spatial);

    sky::ThreadPool pool(4);
    serverRepl.SetWorkerPool(&pool, 4);

    constexpr size_t CLIENT_COUNT = 24;
    struct SoakClient {
        std::unique_ptr<LoopbackTransport> backend;
        std::unique_ptr<NetworkHost>       host;
        std::unique_ptr<MockSource>        source;
        std::unique_ptr<ReplicationHost>   repl;
        ConnectionId                       conn    = INVALID_CONNECTION_ID;
        SessionId                          session = INVALID_SESSION_ID;
    };
    std::vector<SoakClient> clients;
    clients.reserve(CLIENT_COUNT);
    for (size_t i = 0; i < CLIENT_COUNT; ++i) {
        SoakClient c;
        c.backend = std::make_unique<LoopbackTransport>(hub);
        ASSERT_TRUE(c.backend->Init());
        NetworkHostConfig cliCfg;
        cliCfg.role = NetworkRole::Client;
        c.host      = std::make_unique<NetworkHost>(cliCfg);
        ASSERT_TRUE(c.host->AttachTransport(NetworkRole::Client, c.backend.get()));
        ASSERT_TRUE(c.host->Start());
        c.source = std::make_unique<MockSource>();
        c.repl   = std::make_unique<ReplicationHost>(*c.host, *c.source, replCfg);
        c.repl->SetServer(false);
        clients.push_back(std::move(c));
    }
    for (auto &c : clients) {
        c.host->AddConnectObserver([&c](ConnectionId id) { c.conn = id; });
        c.host->AddSessionObserver([&c](ConnectionId, SessionId s) { c.session = s; });
        ASSERT_TRUE(IsValid(c.host->Connect(NetworkAddress::Parse("127.0.0.1:42015"))));
    }

    auto pumpNetwork = [&](bool advanceRepl) {
        serverHost.Update();
        if (advanceRepl) {
            serverRepl.Update(1.0 / 30.0);
        }
        for (auto &c : clients) {
            c.host->Update();
            if (advanceRepl) {
                c.repl->Update(1.0 / 30.0);
            }
        }
    };

    for (int i = 0; i < 6; ++i) {
        pumpNetwork(false);
    }
    ASSERT_EQ(serverRepl.ConnectionCount(), CLIENT_COUNT);

    NetworkSimulatorConfig chaoticSim;
    chaoticSim.enabled  = true;
    chaoticSim.dropRate = 0.15f;
    chaoticSim.seed     = 777u;
    serverBackend.SetSimulator(chaoticSim);

    for (uint32_t tick = 1; tick <= 40; ++tick) {
        for (auto *rec : serverSource.records) {
            rec->state[1] = static_cast<uint8_t>(tick);
            rec->state[2] = static_cast<uint8_t>(tick ^ 0x5Au);
        }
        const auto activeConns = serverRepl.GetConnections();
        for (size_t idx = 0; idx < activeConns.size(); ++idx) {
            const float vx = (idx % 2 == 0) ? 20.0f : 50.0f;
            serverRepl.SetViewerInterest(activeConns[idx], ViewerInterest{SpatialPosition{vx, 0.0f, 0.0f}, 45.0f, 55.0f});
        }
        if (tick == 15) {
            ASSERT_TRUE(ring.AddKey(2, ResumeKeyRing::DeriveKeyFromSeed(0x2222222222222222ull), 0, true));
            ASSERT_TRUE(serverHost.SetKeyRing(ring));
        }
        if (tick == 20) {
            for (size_t i = 0; i < 4; ++i) {
                clients[i].host->Disconnect(clients[i].conn, DisconnectReason::LocalClose);
            }
            pumpNetwork(false);
            for (size_t i = 0; i < 4; ++i) {
                ASSERT_TRUE(IsValid(clients[i].host->Connect(NetworkAddress::Parse("127.0.0.1:42015"))));
            }
        }
        pumpNetwork(true);
    }

    serverBackend.SetSimulator(NetworkSimulatorConfig{});
    for (const ConnectionId cid : serverRepl.GetConnections()) {
        serverRepl.SetViewerInterest(cid, ViewerInterest{SpatialPosition{30.0f, 0.0f, 0.0f}, 200.0f, 220.0f});
    }
    for (auto *rec : serverSource.records) {
        rec->state[1] = 200u;
        rec->state[2] = 201u;
    }
    for (int settle = 0; settle < 10; ++settle) {
        pumpNetwork(true);
    }

    EXPECT_EQ(serverRepl.ConnectionCount(), CLIENT_COUNT);
    for (const auto &c : clients) {
        ASSERT_EQ(c.source->records.size(), 30u);
        auto *r1  = static_cast<MockRecord *>(c.source->FindReplica(1, 100));
        auto *r30 = static_cast<MockRecord *>(c.source->FindReplica(30, 100));
        ASSERT_NE(r1, nullptr);
        ASSERT_NE(r30, nullptr);
        EXPECT_EQ(r1->state[1], 200u);
        EXPECT_EQ(r30->state[2], 201u);
    }
}
