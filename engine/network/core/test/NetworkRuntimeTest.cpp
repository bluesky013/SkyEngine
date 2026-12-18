//
// Created on 2026/09/25.
//

#include <network/NetworkHost.h>

#include "Harness.h"

#include <atomic>
#include <chrono>
#include <gtest/gtest.h>
#include <thread>

using namespace sky::net;
using namespace sky::net::test;

TEST(NetworkThreadingTest, OwnedThreadDeliversCallbacksOnCallerThread)
{
    LoopbackHub     hub;
    TransportConfig cfg;
    cfg.hub = &hub;
    LoopbackTransport serverBackend(cfg);
    LoopbackTransport clientBackend(cfg);
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig serverConfig;
    serverConfig.role = NetworkRole::Server;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    server.AttachTransport(NetworkRole::Server, &serverBackend);
    ASSERT_TRUE(server.Listen(NetworkAddress::Parse(LOOPBACK_ADDR)));

    int          serverConnected = 0;
    ConnectionId serverConn      = INVALID_CONNECTION_ID;
    server.SetConnectHandler([&](ConnectionId id) {
        ++serverConnected;
        serverConn = id;
    });

    NetworkHostConfig clientConfig;
    clientConfig.role = NetworkRole::Client;
    NetworkHost client(clientConfig);
    client.AttachTransport(NetworkRole::Client, &clientBackend);

    const std::thread::id mainThread = std::this_thread::get_id();
    std::atomic<bool>     callbackOnMain{true};
    std::atomic<int>      received{0};
    client.SetConnectHandler([&](ConnectionId) {
        if (std::this_thread::get_id() != mainThread) {
            callbackOnMain.store(false);
        }
    });
    client.SetMessageHandler([&](ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t>) {
        if (std::this_thread::get_id() != mainThread) {
            callbackOnMain.store(false);
        }
        received.fetch_add(1);
    });

    client.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(client.Start());
    client.Connect(NetworkAddress::Parse(LOOPBACK_ADDR));

    int        sent     = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline && received.load() < 2) {
        server.Update();
        client.Update();

        if (serverConnected == 1 && server.IsAuthenticated(serverConn) && sent < 2) {
            uint8_t byte = static_cast<uint8_t>(sent);
            server.Send(serverConn, 1, std::span<const uint8_t>(&byte, 1), DeliveryMode::ReliableOrdered);
            ++sent;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    client.Stop();

    EXPECT_TRUE(callbackOnMain.load());
    EXPECT_EQ(serverConnected, 1);
    EXPECT_GE(received.load(), 2);
}

TEST(NetworkOverflowTest, QueueOverflowDisconnectsWithBackpressure)
{
    NetPair pair;
    pair.Init(2);
    pair.Pump(20);
    ASSERT_EQ(pair.serverConnected, 1);

    for (int i = 0; i < 6; ++i) {
        uint8_t byte = static_cast<uint8_t>(i);
        pair.client->Send(pair.clientConn, 1, std::span<const uint8_t>(&byte, 1), DeliveryMode::ReliableOrdered);
    }
    pair.server->Update();

    EXPECT_EQ(pair.serverDisconnected, 1);
    EXPECT_EQ(pair.lastServerReason, DisconnectReason::Backpressure);
    EXPECT_GE(pair.server->GetStats().messagesDropped, 1u);
}

TEST(NetworkSecurityTest, RequireEncryptionBlocksPlaintextTransport)
{
    LoopbackTransport backend;
    ASSERT_TRUE(backend.Init());

    NetworkHostConfig cfg;
    cfg.role              = NetworkRole::Server;
    cfg.requireEncryption = true;
    NetworkHost host(cfg);
    EXPECT_FALSE(host.AttachTransport(NetworkRole::Server, &backend));
    EXPECT_FALSE(host.Start());
}

TEST(NetworkSecurityTest, UnauthenticatedDataChannelBlockedBeforeHelloAck)
{
    LoopbackHub     hub;
    TransportConfig cfg;
    cfg.hub = &hub;
    LoopbackTransport serverTransport(cfg);
    LoopbackTransport clientTransport(cfg);
    ASSERT_TRUE(serverTransport.Init());
    ASSERT_TRUE(clientTransport.Init());

    NetworkHostConfig serverConfig = ServerHostConfig();
    serverConfig.requireHandshake  = true;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    server.AttachTransport(NetworkRole::Server, &serverTransport);
    ASSERT_TRUE(server.Listen(NetworkAddress::Parse("loopback:9705")));

    uint32_t userMessages = 0;
    server.RegisterChannelHandler(
        CHANNEL_USER_BASE, [&](ConnectionId, ChannelId, MessageSequence, std::span<const uint8_t>) { ++userMessages; });

    // Connect directly via raw transport without sending Hello, then inject a framed user packet.
    const ConnectionId rawConn = clientTransport.Connect(ConnectDesc{NetworkAddress::Parse("loopback:9705"), 0});
    ASSERT_TRUE(IsValid(rawConn));
    server.Update();

    const uint8_t framedUser[3] = {CHANNEL_USER_BASE, 0, 0xAA};
    ASSERT_EQ(clientTransport.Send(rawConn, 0, framedUser, DeliveryMode::ReliableOrdered), NetResult::Ok);
    server.Update();

    EXPECT_EQ(userMessages, 0u);
    EXPECT_GE(server.GetStats().protocolErrors, 1u);
}

TEST(NetworkSecurityTest, PerConnectionQuotaIsolatesAbusiveClient)
{
    LoopbackHub     hub;
    TransportConfig cfg;
    cfg.hub = &hub;
    LoopbackTransport serverBackend(cfg);
    LoopbackTransport clientABackend(cfg);
    LoopbackTransport clientBBackend(cfg);
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientABackend.Init());
    ASSERT_TRUE(clientBBackend.Init());

    NetworkHostConfig serverConfig;
    serverConfig.role                       = NetworkRole::Server;
    serverConfig.eventQueueCapacity         = 64;
    serverConfig.perConnectionQueueCapacity = 3;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    server.AttachTransport(NetworkRole::Server, &serverBackend);
    ASSERT_TRUE(server.Listen(NetworkAddress::Parse("loopback:9710")));

    std::vector<ConnectionId> disconnected;
    server.AddDisconnectObserver([&](ConnectionId id, DisconnectReason reason) {
        if (reason == DisconnectReason::Backpressure) {
            disconnected.push_back(id);
        }
    });

    NetworkHost clientA(ClientHostConfig());
    NetworkHost clientB(ClientHostConfig());
    clientA.AttachTransport(NetworkRole::Client, &clientABackend);
    clientB.AttachTransport(NetworkRole::Client, &clientBBackend);
    const ConnectionId connA = clientA.Connect(NetworkAddress::Parse("loopback:9710"));
    const ConnectionId connB = clientB.Connect(NetworkAddress::Parse("loopback:9710"));

    for (int i = 0; i < 20; ++i) {
        clientA.Update();
        clientB.Update();
        server.Update();
    }
    ASSERT_EQ(server.GetStats().activeConnections, 2u);

    const uint8_t b = 1;
    for (int i = 0; i < 6; ++i) {
        clientA.Send(connA, 1, std::span<const uint8_t>(&b, 1), DeliveryMode::ReliableOrdered);
    }
    clientB.Send(connB, 1, std::span<const uint8_t>(&b, 1), DeliveryMode::ReliableOrdered);
    server.Update();
    clientA.Update();
    clientB.Update();
    server.Update();

    EXPECT_EQ(disconnected.size(), 1u);
    EXPECT_EQ(server.GetStats().activeConnections, 1u);
}

TEST(NetworkSecurityTest, RateLimitDisconnectsOffendingPeer)
{
    uint64_t nowMs = 1000;
    NetPair  pair;
    pair.serverBackend.Init();
    pair.clientBackend.Init();
    pair.server = std::make_unique<NetworkHost>([&]() {
        NetworkHostConfig cfg = ServerHostConfig();
        cfg.maxPacketsPerSec  = 3;
        return cfg;
    }());
    pair.server->SetServer(true);
    pair.server->SetClock([&]() { return nowMs; });
    pair.server->AttachTransport(NetworkRole::Server, &pair.serverBackend);
    pair.server->AddDisconnectObserver([&](ConnectionId, DisconnectReason reason) {
        ++pair.serverDisconnected;
        pair.lastServerReason = reason;
    });
    ASSERT_TRUE(pair.server->Listen(NetworkAddress::Parse("loopback:9720")));

    pair.client = std::make_unique<NetworkHost>(ClientHostConfig());
    pair.client->AttachTransport(NetworkRole::Client, &pair.clientBackend);
    pair.clientConn = pair.client->Connect(NetworkAddress::Parse("loopback:9720"));
    pair.Pump(10);

    const uint8_t byte = 0x42;
    for (int i = 0; i < 5; ++i) {
        pair.client->Send(pair.clientConn, 1, std::span<const uint8_t>(&byte, 1), DeliveryMode::ReliableOrdered);
    }
    pair.Pump(4);
    EXPECT_GE(pair.serverDisconnected, 1);
    EXPECT_EQ(pair.lastServerReason, DisconnectReason::Backpressure);
}

TEST(NetworkThreadingTest, WakeupCalledInOwnedThreadModeWhenSupported)
{
    struct WakeupTransport final : public ITransport {
        NetworkBackendCaps caps;
        std::atomic<int>   wakeups{0};

        WakeupTransport()
        {
            caps.reliable                     = true;
            caps.client                       = true;
            caps.server                       = true;
            caps.threading.supportsHostThread = true;
            caps.threading.wakeupSupport      = true;
        }
        const NetworkBackendCaps &GetCaps() const override { return caps; }
        bool                      Init() override { return true; }
        void                      Shutdown() override {}
        bool                      Listen(const ListenDesc &, NetworkAddress *) override { return false; }
        void                      StopListen() override {}
        bool                      IsListening() const override { return false; }
        NetworkAddress            GetListenAddress() const override { return {}; }
        ConnectionId              Connect(const ConnectDesc &) override { return INVALID_CONNECTION_ID; }
        uint32_t                  Pump(INetEventSink &, uint32_t, uint32_t waitMs) override
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(waitMs > 0 ? 1 : 0));
            return 0;
        }
        void      Wakeup() override { wakeups.fetch_add(1); }
        NetResult Send(ConnectionId, ChannelId, std::span<const uint8_t>, DeliveryMode) override
        {
            return NetResult::NotConnected;
        }
        void     Close(ConnectionId, DisconnectReason) override {}
        uint32_t GetRttMs(ConnectionId) const override { return 0; }
    };

    WakeupTransport   backend;
    NetworkHostConfig cfg;
    cfg.role     = NetworkRole::Server;
    cfg.ioWaitMs = 5;
    NetworkHost host(cfg);
    host.AttachTransport(NetworkRole::Server, &backend);
    host.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(host.Start());
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    host.Stop();
    EXPECT_GE(backend.wakeups.load(), 1);
}

TEST(NetworkRuntimeTest, BufferPoolRecyclesTiersAndTracksHits)
{
    NetBufferPool pool(8);
    {
        PooledNetBuffer b1 = pool.Acquire(64);
        EXPECT_GE(b1.Capacity(), 128u);
        EXPECT_EQ(b1.Size(), 64u);
        PooledNetBuffer b2 = pool.Acquire(1000);
        EXPECT_GE(b2.Capacity(), 1536u);
        PooledNetBuffer b3 = pool.Acquire(8192);
        EXPECT_EQ(b3.Size(), 8192u);
        const NetBufferPoolStats active = pool.GetStats();
        EXPECT_EQ(active.misses, 2u);
        EXPECT_EQ(active.oversizedAllocations, 1u);
        EXPECT_EQ(active.inUse, 2u);
    }
    const NetBufferPoolStats afterFree = pool.GetStats();
    EXPECT_EQ(afterFree.inUse, 0u);
    EXPECT_EQ(afterFree.cached, 2u);

    {
        PooledNetBuffer reused = pool.Acquire(100);
        EXPECT_EQ(reused.Size(), 100u);
    }
    const NetBufferPoolStats afterReuse = pool.GetStats();
    EXPECT_EQ(afterReuse.hits, 1u);
    EXPECT_EQ(afterReuse.misses, 2u);
}

TEST(NetworkRuntimeTest, OwnedThreadSpawnsPerLaneWorkersWhenTransportSupportsPumpLane)
{
    struct MultiLaneStubTransport final : public ITransport {
        NetworkBackendCaps    caps;
        std::atomic<uint32_t> lanePumps[4]{};
        std::atomic<uint32_t> laneWakeups[4]{};

        MultiLaneStubTransport()
        {
            caps.reliable                      = true;
            caps.ordered                       = true;
            caps.server                        = true;
            caps.threading.supportsHostThread  = true;
            caps.threading.wakeupSupport       = true;
            caps.threading.supportsPerLanePump = true;
            caps.threading.ioThreadCount       = 4;
            caps.maxPayload                    = 1200;
        }

        const NetworkBackendCaps &GetCaps() const override { return caps; }
        bool                      Init() override { return true; }
        void                      Shutdown() override {}
        bool                      Listen(const ListenDesc &, NetworkAddress *) override { return false; }
        void                      StopListen() override {}
        bool                      IsListening() const override { return false; }
        NetworkAddress            GetListenAddress() const override { return {}; }
        ConnectionId              Connect(const ConnectDesc &) override { return INVALID_CONNECTION_ID; }
        uint32_t                  Pump(INetEventSink &, uint32_t, uint32_t) override { return 0; }
        uint32_t                  PumpLane(uint32_t laneIndex, INetEventSink &, uint32_t, uint32_t waitMs) override
        {
            if (laneIndex < 4u) {
                lanePumps[laneIndex].fetch_add(1u);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(waitMs > 0 ? 1 : 0));
            return 0;
        }
        void WakeupLane(uint32_t laneIndex) override
        {
            if (laneIndex < 4u) {
                laneWakeups[laneIndex].fetch_add(1u);
            }
        }
        NetResult Send(ConnectionId, ChannelId, std::span<const uint8_t>, DeliveryMode) override
        {
            return NetResult::NotConnected;
        }
        void     Close(ConnectionId, DisconnectReason) override {}
        uint32_t GetRttMs(ConnectionId) const override { return 0; }
    };

    MultiLaneStubTransport backend;
    NetworkHostConfig      cfg;
    cfg.role      = NetworkRole::Server;
    cfg.laneCount = 4;
    cfg.ioWaitMs  = 2;
    NetworkHost host(cfg);
    host.AttachTransport(NetworkRole::Server, &backend);
    host.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(host.Start());
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    host.Stop();

    for (uint32_t i = 0; i < 4u; ++i) {
        EXPECT_GE(backend.lanePumps[i].load(), 1u);
        EXPECT_GE(backend.laneWakeups[i].load(), 1u);
    }
}

TEST(NetworkRuntimeTest, OwnedThreadMarshalsListenConnectAndReconnectOntoIoThread)
{
    struct ThreadCheckingTransport final : public ITransport {
        NetworkBackendCaps    caps;
        NetworkAddress        listenAddr;
        bool                  listening = false;
        std::mutex            mutex;
        std::thread::id       pumpThread{};
        std::thread::id       listenThread{};
        std::thread::id       connectThread{};
        std::atomic<uint32_t> connectCalls{0};
        std::atomic<bool>     emitDisconnect{false};
        ConnectionId          nextId{1, 1};
        ConnectionId          activeId = INVALID_CONNECTION_ID;

        ThreadCheckingTransport()
        {
            caps.reliable                     = true;
            caps.ordered                      = true;
            caps.client                       = true;
            caps.server                       = true;
            caps.threading.supportsHostThread = true;
            caps.threading.threadSafeSend     = false;
            caps.threading.wakeupSupport      = true;
            caps.maxPayload                   = 1200;
        }

        const NetworkBackendCaps &GetCaps() const override { return caps; }
        bool                      Init() override { return true; }
        void                      Shutdown() override {}
        bool                      Listen(const ListenDesc &desc, NetworkAddress *boundOut) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            listenThread = std::this_thread::get_id();
            listenAddr   = desc.address;
            listening    = true;
            if (boundOut != nullptr) {
                *boundOut = desc.address;
            }
            return true;
        }
        void           StopListen() override { listening = false; }
        bool           IsListening() const override { return listening; }
        NetworkAddress GetListenAddress() const override { return listenAddr; }
        ConnectionId   Connect(const ConnectDesc &) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            connectThread = std::this_thread::get_id();
            activeId      = nextId;
            nextId.index += 1;
            connectCalls.fetch_add(1u);
            return activeId;
        }
        uint32_t Pump(INetEventSink &sink, uint32_t, uint32_t waitMs) override
        {
            ConnectionId connected = INVALID_CONNECTION_ID;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (pumpThread == std::thread::id{}) {
                    pumpThread = std::this_thread::get_id();
                }
                if (IsValid(activeId)) {
                    connected = activeId;
                    activeId  = INVALID_CONNECTION_ID;
                }
            }
            uint32_t delivered = 0;
            if (IsValid(connected)) {
                sink.OnConnected(connected);
                ++delivered;
                if (emitDisconnect.exchange(false)) {
                    sink.OnDisconnected(connected, DisconnectReason::RemoteClose);
                    ++delivered;
                }
            } else if (waitMs > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return delivered;
        }
        NetResult Send(ConnectionId, ChannelId, std::span<const uint8_t>, DeliveryMode) override
        {
            return NetResult::Ok;
        }
        void     Close(ConnectionId, DisconnectReason) override {}
        uint32_t GetRttMs(ConnectionId) const override { return 0; }
    };

    ThreadCheckingTransport backend;
    backend.emitDisconnect.store(true);

    NetworkHostConfig cfg;
    cfg.role                      = NetworkRole::Client;
    cfg.autoReconnect             = true;
    cfg.reconnectInitialBackoffMs = 1;
    cfg.reconnectMaxBackoffMs     = 10;
    cfg.ioWaitMs                  = 2;
    NetworkHost host(cfg);
    host.AttachTransport(NetworkRole::Server, &backend);
    host.AttachTransport(NetworkRole::Client, &backend);
    host.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(host.Start());

    const std::thread::id mainThread = std::this_thread::get_id();
    ASSERT_TRUE(host.Listen(NetworkAddress::Parse("127.0.0.1:41001"), 8));
    const ConnectionId first = host.Connect(NetworkAddress::Parse("127.0.0.1:41001"));
    ASSERT_TRUE(IsValid(first));

    for (int i = 0; i < 80 && backend.connectCalls.load() < 2u; ++i) {
        host.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    host.Stop();

    EXPECT_GE(backend.connectCalls.load(), 2u);
    EXPECT_NE(backend.pumpThread, std::thread::id{});
    EXPECT_NE(backend.pumpThread, mainThread);
    EXPECT_EQ(backend.listenThread, backend.pumpThread);
    EXPECT_EQ(backend.connectThread, backend.pumpThread);
}

TEST(NetworkRuntimeTest, ShardedBufferPoolRecyclesConcurrentlyAcrossLanes)
{
    NetBufferPool            pool(32);
    std::vector<std::thread> workers;
    workers.reserve(4);
    for (uint32_t lane = 0; lane < 4u; ++lane) {
        workers.emplace_back([&pool, lane]() {
            std::vector<uint8_t> payload(64u + lane * 32u, static_cast<uint8_t>(lane + 1u));
            for (int i = 0; i < 200; ++i) {
                PooledNetBuffer b = pool.FrameWithHeader(CHANNEL_USER_BASE, 0, payload, lane);
                ASSERT_EQ(b.Size(), 2u + payload.size());
                ASSERT_EQ(b[0], CHANNEL_USER_BASE);
            }
        });
    }
    for (auto &t : workers) {
        t.join();
    }
    const NetBufferPoolStats stats = pool.GetStats();
    EXPECT_EQ(stats.inUse, 0u);
    EXPECT_GT(stats.hits, 700u);
    EXPECT_GE(stats.cached, 4u);
    pool.ClearCache();
    EXPECT_EQ(pool.GetStats().cached, 0u);
}
