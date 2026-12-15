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
    LoopbackBackend serverBackend;
    LoopbackBackend clientBackend;

    NetworkHostConfig serverConfig;
    serverConfig.role = NetworkRole::Server;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    server.AttachBackend(NetworkRole::Server, &serverBackend);
    server.Listen(NetworkAddress::Parse(LOOPBACK_ADDR));

    int serverConnected = 0;
    ConnectionId serverConn = INVALID_CONNECTION_ID;
    server.SetConnectHandler([&](ConnectionId id) {
        ++serverConnected;
        serverConn = id;
    });

    NetworkHostConfig clientConfig;
    clientConfig.role = NetworkRole::Client;
    NetworkHost client(clientConfig);
    client.AttachBackend(NetworkRole::Client, &clientBackend);

    const std::thread::id mainThread = std::this_thread::get_id();
    std::atomic<bool> callbackOnMain{true};
    std::atomic<int>  received{0};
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
    client.Start();
    client.Connect(NetworkAddress::Parse(LOOPBACK_ADDR));

    int sent = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline && received.load() < 2) {
        server.Update();
        client.Update();

        if (serverConnected == 1 && sent < 2) {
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

    // Send more messages in one pump cycle than the server queue can hold.
    for (int i = 0; i < 6; ++i) {
        uint8_t byte = static_cast<uint8_t>(i);
        pair.client->Send(pair.clientConn, 1, std::span<const uint8_t>(&byte, 1), DeliveryMode::ReliableOrdered);
    }
    pair.server->Update();

    EXPECT_EQ(pair.serverDisconnected, 1);
    EXPECT_EQ(pair.lastServerReason, DisconnectReason::Backpressure);
    EXPECT_GE(pair.server->GetStats().messagesDropped, 1u);
}

TEST(NetworkSecurityTest, RequireEncryptionBlocksPlaintextBackend)
{
    LoopbackBackend backend;
    ASSERT_TRUE(backend.Init());

    NetworkHostConfig cfg;
    cfg.role              = NetworkRole::Server;
    cfg.requireEncryption = true;
    NetworkHost host(cfg);
    host.AttachBackend(NetworkRole::Server, &backend);
    EXPECT_FALSE(host.Start());
}

TEST(NetworkSecurityTest, PerConnectionQuotaIsolatesAbusiveClient)
{
    LoopbackBackend serverBackend;
    LoopbackBackend clientABackend;
    LoopbackBackend clientBBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientABackend.Init());
    ASSERT_TRUE(clientBBackend.Init());

    NetworkHostConfig serverConfig;
    serverConfig.role                       = NetworkRole::Server;
    serverConfig.eventQueueCapacity         = 64;
    serverConfig.perConnectionQueueCapacity = 3;
    NetworkHost server(serverConfig);
    server.SetServer(true);
    server.AttachBackend(NetworkRole::Server, &serverBackend);
    server.Listen(NetworkAddress::Parse("loopback:9710"));

    std::vector<ConnectionId> disconnected;
    server.AddDisconnectObserver([&](ConnectionId id, DisconnectReason reason) {
        if (reason == DisconnectReason::Backpressure) {
            disconnected.push_back(id);
        }
    });

    NetworkHost clientA(ClientHostConfig());
    NetworkHost clientB(ClientHostConfig());
    clientA.AttachBackend(NetworkRole::Client, &clientABackend);
    clientB.AttachBackend(NetworkRole::Client, &clientBBackend);
    const ConnectionId connA = clientA.Connect(NetworkAddress::Parse("loopback:9710"));
    const ConnectionId connB = clientB.Connect(NetworkAddress::Parse("loopback:9710"));

    for (int i = 0; i < 20; ++i) {
        clientA.Update();
        clientB.Update();
        server.Update();
    }
    ASSERT_EQ(server.GetStats().activeConnections, 2u);

    // Client A floods beyond perConnectionQueueCapacity(3) while Client B sends 1 message.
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
    NetPair pair;
    pair.server = std::make_unique<NetworkHost>([&]() {
        NetworkHostConfig cfg = ServerHostConfig();
        cfg.maxPacketsPerSec  = 3;
        return cfg;
    }());
    pair.server->SetServer(true);
    pair.server->SetClock([&]() { return nowMs; });
    pair.server->AttachBackend(NetworkRole::Server, &pair.serverBackend);
    pair.server->AddDisconnectObserver([&](ConnectionId, DisconnectReason reason) {
        ++pair.serverDisconnected;
        pair.lastServerReason = reason;
    });
    pair.server->Listen(NetworkAddress::Parse("loopback:9720"));

    pair.client = std::make_unique<NetworkHost>(ClientHostConfig());
    pair.client->AttachBackend(NetworkRole::Client, &pair.clientBackend);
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
    struct WakeupBackend final : public INetBackend {
        NetworkBackendCaps caps;
        std::atomic<int>   wakeups{0};

        WakeupBackend()
        {
            caps.reliable                   = true;
            caps.client                     = true;
            caps.server                     = true;
            caps.threading.supportsCallerPump = true;
            caps.threading.supportsHostThread = true;
            caps.threading.wakeupSupport    = true;
        }
        const NetworkBackendCaps &GetCaps() const override { return caps; }
        bool Init() override { return true; }
        void Shutdown() override {}
        INetListener *Listen(const ListenDesc &) override { return nullptr; }
        ConnectionId Connect(const ConnectDesc &) override { return INVALID_CONNECTION_ID; }
        uint32_t Pump(INetEventSink &, uint32_t, uint32_t waitMs) override
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(waitMs > 0 ? 1 : 0));
            return 0;
        }
        void Wakeup() override { wakeups.fetch_add(1); }
        INetConnection *GetConnection(ConnectionId) override { return nullptr; }
    };

    WakeupBackend backend;
    NetworkHostConfig cfg;
    cfg.role     = NetworkRole::Server;
    cfg.ioWaitMs = 5;
    NetworkHost host(cfg);
    host.AttachBackend(NetworkRole::Server, &backend);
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

TEST(NetworkRuntimeTest, OwnedThreadSpawnsPerLaneWorkersWhenBackendSupportsPumpLane)
{
    struct MultiLaneStubBackend final : public INetBackend {
        NetworkBackendCaps caps;
        std::atomic<uint32_t> lanePumps[4]{};
        std::atomic<uint32_t> laneWakeups[4]{};

        MultiLaneStubBackend()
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
        bool Init() override { return true; }
        void Shutdown() override {}
        INetListener *Listen(const ListenDesc &) override { return nullptr; }
        ConnectionId Connect(const ConnectDesc &) override { return INVALID_CONNECTION_ID; }
        uint32_t Pump(INetEventSink &, uint32_t, uint32_t) override { return 0; }
        uint32_t PumpLane(uint32_t laneIndex, INetEventSink &, uint32_t, uint32_t waitMs) override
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
        INetConnection *GetConnection(ConnectionId) override { return nullptr; }
    };

    MultiLaneStubBackend backend;
    NetworkHostConfig cfg;
    cfg.role      = NetworkRole::Server;
    cfg.laneCount = 4;
    cfg.ioWaitMs  = 2;
    NetworkHost host(cfg);
    host.AttachBackend(NetworkRole::Server, &backend);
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
    struct ThreadCheckingBackend final : public INetBackend {
        struct StubListener final : public INetListener {
            NetworkAddress addr;
            void Broadcast(ChannelId, std::span<const uint8_t>, DeliveryMode) override {}
            NetworkAddress GetAddress() const override { return addr; }
            void Close() override {}
        };

        NetworkBackendCaps caps;
        StubListener       listener;
        std::mutex         mutex;
        std::thread::id    pumpThread{};
        std::thread::id    listenThread{};
        std::thread::id    connectThread{};
        std::atomic<uint32_t> connectCalls{0};
        std::atomic<bool>  emitDisconnect{false};
        ConnectionId       nextId{1, 1};
        ConnectionId       activeId = INVALID_CONNECTION_ID;

        ThreadCheckingBackend()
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
        bool Init() override { return true; }
        void Shutdown() override {}
        INetListener *Listen(const ListenDesc &desc) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            listenThread  = std::this_thread::get_id();
            listener.addr = desc.address;
            return &listener;
        }
        ConnectionId Connect(const ConnectDesc &) override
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
        INetConnection *GetConnection(ConnectionId) override { return nullptr; }
    };

    ThreadCheckingBackend backend;
    backend.emitDisconnect.store(true);

    NetworkHostConfig cfg;
    cfg.role                      = NetworkRole::Client;
    cfg.autoReconnect             = true;
    cfg.reconnectInitialBackoffMs = 1;
    cfg.reconnectMaxBackoffMs     = 10;
    cfg.ioWaitMs                  = 2;
    NetworkHost host(cfg);
    host.AttachBackend(NetworkRole::Server, &backend);
    host.AttachBackend(NetworkRole::Client, &backend);
    host.SetThreadingModel(NetworkThreading::OwnedThread);
    ASSERT_TRUE(host.Start());

    const std::thread::id mainThread = std::this_thread::get_id();
    INetListener *listener = host.Listen(NetworkAddress::Parse("127.0.0.1:41001"), 8);
    ASSERT_NE(listener, nullptr);
    const ConnectionId first = host.Connect(NetworkAddress::Parse("127.0.0.1:41001"));
    ASSERT_TRUE(IsValid(first));

    // Pump main-thread Update() until auto-reconnect fires on the OwnedThread I/O worker.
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
