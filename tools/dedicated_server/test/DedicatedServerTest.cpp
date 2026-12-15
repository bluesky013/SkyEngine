//
// Created on 2026/12/13.
//

#include <dedicated_server/DedicatedServerHost.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/World.h>
#include <network/NetworkHost.h>
#include <network/asio/AsioControlServer.h>
#include <network/asio/AsioWebSocketBackend.h>
#include <network/control/ControlPlaneService.h>
#include <network/enet/EnetBackend.h>
#include <network/replication/ReplicationHost.h>
#include <network/world/ActorReplicationSource.h>
#include <network/world/NetIdentityComponent.h>
#include <network/world/NetworkRpcHost.h>
#include <network/world/NetworkWorldHost.h>
#ifdef SKY_DEDICATED_SERVER_GNS
#include <network/gns/GnsBackend.h>
#endif

#include <atomic>
#include <chrono>
#include <gtest/gtest.h>
#include <thread>

using namespace sky;
using namespace sky::net;

namespace {

    constexpr ReplicationTypeId ROTATE_REPL_TYPE = 501;

} // namespace

TEST(DedicatedServerTest, TwoInstancesGracefulDrainAndRedirectHandover)
{
    // Shared 256-bit key ring distributed to both dedicated server instances.
    ResumeKeyRing sharedRing;
    sharedRing.AddKey(10u, ResumeKeyRing::DeriveKeyFromSeed(0xD500112233445566ull), 0, true);

    DedicatedServerConfig oldCfg;
    oldCfg.gameBindAddress    = "127.0.0.1:39701";
    oldCfg.controlBindAddress = "127.0.0.1:39711";
    oldCfg.tickRateHz         = 30;
    oldCfg.keyRing            = sharedRing;

    DedicatedServerConfig newCfg;
    newCfg.gameBindAddress    = "127.0.0.1:39702";
    newCfg.controlBindAddress = "127.0.0.1:39712";
    newCfg.tickRateHz         = 30;
    newCfg.keyRing            = sharedRing;

    DedicatedServerHost oldDs(oldCfg);
    DedicatedServerHost newDs(newCfg);
    ASSERT_TRUE(oldDs.Start());
    ASSERT_TRUE(newDs.Start());

    const Uuid rotateTypeId = TypeInfoObj<SimpleRotateComponent>::Get()->RtInfo()->registeredId;
    oldDs.GetReplicationSource()->RegisterComponent(rotateTypeId, ROTATE_REPL_TYPE);
    newDs.GetReplicationSource()->RegisterComponent(rotateTypeId, ROTATE_REPL_TYPE);

    // Boot a real ENet client with its own World + ReplicationHost + NetworkWorldHost.
    EnetBackend clientBackend;
    ASSERT_TRUE(clientBackend.Init());
    NetworkHostConfig clientCfg;
    clientCfg.role = NetworkRole::Client;
    NetworkHost clientHost(clientCfg);
    ASSERT_TRUE(clientHost.AttachBackend(NetworkRole::Client, &clientBackend));

    std::unique_ptr<World> clientWorld(World::CreateWorld());
    ActorReplicationSource clientSource(*clientWorld);
    clientSource.RegisterComponent(rotateTypeId, ROTATE_REPL_TYPE);
    ReplicationHost  clientRepl(clientHost, clientSource);
    NetworkWorldHost clientWorldHost(clientHost, *clientWorld);

    SessionId initialSession    = INVALID_SESSION_ID;
    SessionId handedOverSession = INVALID_SESSION_ID;
    bool      redirected        = false;
    clientHost.AddSessionObserver([&](ConnectionId, SessionId s) {
        if (!IsValid(initialSession)) {
            initialSession = s;
        } else {
            handedOverSession = s;
        }
    });
    clientHost.AddRedirectObserver([&](const NetworkAddress &target, SessionId, const ResumeToken &token) {
        redirected = true;
        clientHost.Connect(target, &token);
    });

    clientHost.Connect(NetworkAddress::Parse("127.0.0.1:39701"));

    auto pumpAll = [&](int steps) {
        for (int i = 0; i < steps; ++i) {
            oldDs.Step(1.0 / 30.0);
            newDs.Step(1.0 / 30.0);
            clientHost.Update();
            clientWorldHost.PostTickApply();
            clientRepl.Update(1.0 / 30.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };

    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < connectDeadline && !IsValid(initialSession)) {
        pumpAll(1);
    }
    ASSERT_TRUE(IsValid(initialSession));
    EXPECT_EQ(oldDs.GetGameHost()->GetStats().activeConnections, 1u);

    // Spawn an authoritative actor on OldDS and verify full UUID spawn + component replication to client.
    const Uuid actorId = Uuid::CreateWithSeed(424242);
    auto      *oldActor = oldDs.GetWorld()->CreateActor(actorId);
    auto      *oldRot   = oldActor->AddComponent<SimpleRotateComponent>();
    ASSERT_NE(oldRot, nullptr);
    oldRot->SetSpeed(3.5f);
    oldDs.GetWorldHost()->BroadcastActorSpawn(actorId, 1u, initialSession);

    const auto replDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < replDeadline) {
        pumpAll(1);
        if (auto *cActor = clientWorld->GetActorByUuid(actorId)) {
            if (auto *cRot = cActor->GetComponent<SimpleRotateComponent>()) {
                if (cRot->GetSpeed() == 3.5f) {
                    break;
                }
            }
        }
    }
    ASSERT_NE(clientWorld->GetActorByUuid(actorId), nullptr);
    ASSERT_NE(clientWorld->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>(), nullptr);
    EXPECT_FLOAT_EQ(clientWorld->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>()->GetSpeed(), 3.5f);

    // Run HTTP orchestrator probes and admin drain/redirect on a helper thread while servers keep stepping.
    std::atomic<bool> httpDone{false};
    ControlHttpResponse readyBefore;
    ControlHttpResponse metricsResp;
    ControlHttpResponse drainResp;
    ControlHttpResponse readyAfter;

    std::thread orchestrator([&]() {
        const NetworkAddress oldCtrl = oldDs.GetControlServer()->GetBoundAddress();
        AsioControlServer::SendHttpRequest(oldCtrl, {"GET", "/readyz", "", ""}, readyBefore);
        AsioControlServer::SendHttpRequest(oldCtrl, {"GET", "/metrics", "", ""}, metricsResp);
        AsioControlServer::SendHttpRequest(
            oldCtrl, {"POST", "/admin/drain", "", "{\"timeoutMs\":3000,\"target\":\"127.0.0.1:39702\"}"}, drainResp);
        AsioControlServer::SendHttpRequest(oldCtrl, {"GET", "/readyz", "", ""}, readyAfter);
        httpDone.store(true);
    });

    const auto handoverDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < handoverDeadline &&
           (!httpDone.load() || !IsValid(handedOverSession) ||
            oldDs.GetGameHost()->GetLifecycleState() != NetworkLifecycle::Closed)) {
        pumpAll(1);
    }
    orchestrator.join();

    EXPECT_EQ(readyBefore.statusCode, 200u);
    EXPECT_EQ(metricsResp.statusCode, 200u);
    EXPECT_NE(metricsResp.body.find("sky_net_active_connections 1"), std::string::npos);
    EXPECT_EQ(drainResp.statusCode, 200u);
    EXPECT_EQ(readyAfter.statusCode, 503u);

    // Seamless stateless session handover to NewDS and graceful shutdown of OldDS.
    EXPECT_TRUE(redirected);
    EXPECT_EQ(handedOverSession, initialSession);
    EXPECT_EQ(newDs.GetGameHost()->GetStats().activeConnections, 1u);
    EXPECT_EQ(oldDs.GetGameHost()->GetLifecycleState(), NetworkLifecycle::Closed);
}

#ifdef SKY_DEDICATED_SERVER_GNS
TEST(DedicatedServerTest, EncryptedGnsGracefulDrainAndRedirectHandover)
{
    // Verify plaintext ENet is rejected when requireEncryption is enabled.
    {
        DedicatedServerConfig badCfg;
        badCfg.gameBindAddress    = "127.0.0.1:39720";
        badCfg.controlBindAddress = "";
        badCfg.gameBackend        = DedicatedGameBackend::Enet;
        badCfg.requireEncryption  = true;
        DedicatedServerHost badDs(badCfg);
        EXPECT_FALSE(badDs.Start());
    }

    ResumeKeyRing sharedRing;
    sharedRing.AddKey(20u, ResumeKeyRing::DeriveKeyFromSeed(0x676E7332303236ull), 0, true);

    DedicatedServerConfig oldCfg;
    oldCfg.gameBindAddress    = "127.0.0.1:39721";
    oldCfg.controlBindAddress = "127.0.0.1:39731";
    oldCfg.gameBackend        = DedicatedGameBackend::Gns;
    oldCfg.requireEncryption  = true;
    oldCfg.tickRateHz         = 30;
    oldCfg.keyRing            = sharedRing;

    DedicatedServerConfig newCfg;
    newCfg.gameBindAddress    = "127.0.0.1:39722";
    newCfg.controlBindAddress = "127.0.0.1:39732";
    newCfg.gameBackend        = DedicatedGameBackend::Gns;
    newCfg.requireEncryption  = true;
    newCfg.tickRateHz         = 30;
    newCfg.keyRing            = sharedRing;

    DedicatedServerHost oldDs(oldCfg);
    DedicatedServerHost newDs(newCfg);
    ASSERT_TRUE(oldDs.Start());
    ASSERT_TRUE(newDs.Start());

    const Uuid rotateTypeId = TypeInfoObj<SimpleRotateComponent>::Get()->RtInfo()->registeredId;
    oldDs.GetReplicationSource()->RegisterComponent(rotateTypeId, ROTATE_REPL_TYPE);
    newDs.GetReplicationSource()->RegisterComponent(rotateTypeId, ROTATE_REPL_TYPE);

    GnsBackend clientBackend;
    ASSERT_TRUE(clientBackend.Init());
    NetworkHostConfig clientCfg;
    clientCfg.role              = NetworkRole::Client;
    clientCfg.requireEncryption = true;
    NetworkHost clientHost(clientCfg);
    ASSERT_TRUE(clientHost.AttachBackend(NetworkRole::Client, &clientBackend));
    ASSERT_TRUE(clientHost.Start());

    std::unique_ptr<World> clientWorld(World::CreateWorld());
    ActorReplicationSource clientSource(*clientWorld);
    clientSource.RegisterComponent(rotateTypeId, ROTATE_REPL_TYPE);
    ReplicationHost  clientRepl(clientHost, clientSource);
    NetworkWorldHost clientWorldHost(clientHost, *clientWorld);

    ConnectionId clientConn        = INVALID_CONNECTION_ID;
    SessionId    initialSession    = INVALID_SESSION_ID;
    SessionId    handedOverSession = INVALID_SESSION_ID;
    bool         redirected        = false;
    clientHost.AddConnectObserver([&](ConnectionId id) { clientConn = id; });
    clientHost.AddSessionObserver([&](ConnectionId, SessionId s) {
        if (!IsValid(initialSession)) {
            initialSession = s;
        } else {
            handedOverSession = s;
        }
    });
    clientHost.AddRedirectObserver([&](const NetworkAddress &target, SessionId, const ResumeToken &token) {
        redirected = true;
        clientHost.Connect(target, &token);
    });

    clientHost.Connect(NetworkAddress::Parse("127.0.0.1:39721"));

    auto pumpAll = [&](int steps) {
        for (int i = 0; i < steps; ++i) {
            oldDs.Step(1.0 / 30.0);
            newDs.Step(1.0 / 30.0);
            clientHost.Update();
            clientWorldHost.PostTickApply();
            clientRepl.Update(1.0 / 30.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };

    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < connectDeadline && !IsValid(initialSession)) {
        pumpAll(1);
    }
    ASSERT_TRUE(IsValid(initialSession));
    EXPECT_TRUE(clientBackend.IsConnectionEncrypted(clientConn));

    // Replicate an authoritative actor over encrypted GNS UDP.
    const Uuid actorId = Uuid::CreateWithSeed(909090);
    auto      *oldActor = oldDs.GetWorld()->CreateActor(actorId);
    auto      *oldRot   = oldActor->AddComponent<SimpleRotateComponent>();
    ASSERT_NE(oldRot, nullptr);
    oldRot->SetSpeed(7.25f);
    oldDs.GetWorldHost()->BroadcastActorSpawn(actorId, 1u, initialSession);

    const auto replDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < replDeadline) {
        pumpAll(1);
        if (auto *cActor = clientWorld->GetActorByUuid(actorId)) {
            if (auto *cRot = cActor->GetComponent<SimpleRotateComponent>()) {
                if (cRot->GetSpeed() == 7.25f) {
                    break;
                }
            }
        }
    }
    ASSERT_NE(clientWorld->GetActorByUuid(actorId), nullptr);
    ASSERT_NE(clientWorld->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>(), nullptr);
    EXPECT_FLOAT_EQ(clientWorld->GetActorByUuid(actorId)->GetComponent<SimpleRotateComponent>()->GetSpeed(), 7.25f);

    std::atomic<bool> httpDone{false};
    ControlHttpResponse drainResp;
    std::thread orchestrator([&]() {
        const NetworkAddress oldCtrl = oldDs.GetControlServer()->GetBoundAddress();
        AsioControlServer::SendHttpRequest(
            oldCtrl, {"POST", "/admin/drain", "", "{\"timeoutMs\":3000,\"target\":\"127.0.0.1:39722\"}"}, drainResp);
        httpDone.store(true);
    });

    const auto handoverDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < handoverDeadline &&
           (!httpDone.load() || !IsValid(handedOverSession) ||
            oldDs.GetGameHost()->GetLifecycleState() != NetworkLifecycle::Closed)) {
        pumpAll(1);
    }
    orchestrator.join();

    EXPECT_EQ(drainResp.statusCode, 200u);
    EXPECT_TRUE(redirected);
    EXPECT_EQ(handedOverSession, initialSession);
    EXPECT_TRUE(clientBackend.IsConnectionEncrypted(clientConn));
    EXPECT_EQ(newDs.GetGameHost()->GetStats().activeConnections, 1u);
    EXPECT_EQ(oldDs.GetGameHost()->GetLifecycleState(), NetworkLifecycle::Closed);
}
#endif

TEST(DedicatedServerTest, CustomBackendFactoryInjectsWebSocketTransport)
{
    DedicatedServerConfig cfg;
    cfg.gameBindAddress    = "127.0.0.1:39731";
    cfg.controlBindAddress = "";
    cfg.gameBackendFactory = []() -> std::unique_ptr<INetBackend> {
        return std::make_unique<AsioWebSocketBackend>();
    };

    DedicatedServerHost ds(cfg);
    ASSERT_TRUE(ds.Start());

    AsioWebSocketBackend clientBackend;
    ASSERT_TRUE(clientBackend.Init());
    NetworkHost client(NetworkHostConfig{});
    ASSERT_TRUE(client.AttachBackend(NetworkRole::Client, &clientBackend));
    ASSERT_TRUE(client.Start());
    bool clientConnected = false;
    client.AddConnectObserver([&](ConnectionId) { clientConnected = true; });
    client.Connect(NetworkAddress::Parse("127.0.0.1:39731"));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline &&
           (!clientConnected || ds.GetGameHost()->GetStats().activeConnections == 0u)) {
        ds.Step(1.0 / 30.0);
        client.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_TRUE(clientConnected);
    EXPECT_EQ(ds.GetGameHost()->GetStats().activeConnections, 1u);

    client.Stop();
    clientBackend.Shutdown();
    ds.Stop();
}

TEST(DedicatedServerTest, DedicatedServerWebSocketWorkersMetricsAndSeamlessActorHandover)
{
    ResumeKeyRing sharedRing;
    sharedRing.AddKey(1, ResumeKeyRing::DeriveKeyFromSeed(0x55AA55AA12345678ull), 0, true);

    // Server B (destination) listens on WebSocket game port + TCP cluster port.
    DedicatedServerConfig dstCfg;
    dstCfg.gameBackend        = DedicatedGameBackend::WebSocket;
    dstCfg.gameBindAddress    = "127.0.0.1:39742";
    dstCfg.controlBindAddress = "";
    dstCfg.clusterBindAddress = "127.0.0.1:39745";
    dstCfg.workerThreads      = 2;
    dstCfg.enableCompression  = true;
    dstCfg.keyRing            = sharedRing;
    DedicatedServerHost dstDs(dstCfg);
    ASSERT_TRUE(dstDs.Start());
    ASSERT_NE(dstDs.GetWorkerPool(), nullptr);
    ASSERT_NE(dstDs.GetRpcHost(), nullptr);

    // Server A (source) listens on WebSocket game port + HTTP control port and connects to Server B's cluster port.
    DedicatedServerConfig srcCfg;
    srcCfg.gameBackend        = DedicatedGameBackend::WebSocket;
    srcCfg.gameBindAddress    = "127.0.0.1:39741";
    srcCfg.controlBindAddress = "127.0.0.1:39749";
    srcCfg.workerThreads      = 2;
    srcCfg.enableCompression  = true;
    srcCfg.keyRing            = sharedRing;
    DedicatedServerHost srcDs(srcCfg);
    ASSERT_TRUE(srcDs.Start());

    const Uuid rotTypeId = TypeInfoObj<SimpleRotateComponent>::Get()->RtInfo()->registeredId;
    srcDs.GetReplicationSource()->RegisterComponent(rotTypeId, ROTATE_REPL_TYPE);
    dstDs.GetReplicationSource()->RegisterComponent(rotTypeId, ROTATE_REPL_TYPE);

    // Connect Server A's cluster host to Server B.
    bool clusterReady = false;
    ConnectionId clusterConn = INVALID_CONNECTION_ID;
    srcDs.GetClusterHost()->AddConnectObserver([&](ConnectionId id) {
        clusterConn  = id;
        clusterReady = true;
    });
    ASSERT_TRUE(IsValid(srcDs.GetClusterHost()->Connect(NetworkAddress::Parse("127.0.0.1:39745"))));

    // Connect a WebSocket game client to Server A.
    AsioWebSocketBackend cliBackend;
    ASSERT_TRUE(cliBackend.Init());
    NetworkHostConfig cliCfg;
    cliCfg.role = NetworkRole::Client;
    NetworkHost cliHost(cliCfg);
    ASSERT_TRUE(cliHost.AttachBackend(NetworkRole::Client, &cliBackend));
    ASSERT_TRUE(cliHost.Start());

    SessionId initialSession = INVALID_SESSION_ID;
    SessionId resumedSession = INVALID_SESSION_ID;
    bool      redirected     = false;
    cliHost.AddSessionObserver([&](ConnectionId, SessionId s) {
        if (!IsValid(initialSession)) {
            initialSession = s;
        } else {
            resumedSession = s;
        }
    });
    cliHost.AddRedirectObserver([&](const NetworkAddress &target, SessionId, const ResumeToken &token) {
        redirected = true;
        cliHost.Connect(target, &token);
    });
    ASSERT_TRUE(IsValid(cliHost.Connect(NetworkAddress::Parse("127.0.0.1:39741"))));

    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < readyDeadline && (!clusterReady || !IsValid(initialSession))) {
        srcDs.Step(1.0 / 30.0);
        dstDs.Step(1.0 / 30.0);
        cliHost.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(clusterReady);
    ASSERT_TRUE(IsValid(initialSession));

    // Check Prometheus metrics include Phase 4 worker/pool/RPC gauges.
    const std::string prom = srcDs.GetControlService()->FormatPrometheusMetrics();
    EXPECT_NE(prom.find("sky_net_worker_threads 2"), std::string::npos);
    EXPECT_NE(prom.find("sky_net_rpc_sent_total "), std::string::npos);
    EXPECT_NE(prom.find("sky_net_pool_hits_total "), std::string::npos);

    // Spawn an owned authoritative actor on Server A and hand it over to Server B seamlessly.
    const Uuid heroId = Uuid::CreateWithSeed(991122);
    Actor     *heroA  = srcDs.GetWorld()->CreateActor(heroId);
    auto      *rotA   = heroA->AddComponent<SimpleRotateComponent>();
    rotA->SetSpeed(19.5f);
    auto *identA = heroA->AddComponent<NetIdentityComponent>();
    identA->SetNetRole(NetAuthorityRole::Authority);
    identA->SetOwnerSession(initialSession);
    identA->SetArchetypeTag(88u);

    ASSERT_TRUE(srcDs.HandoverActorToPeer(clusterConn, NetworkAddress::Parse("127.0.0.1:39742"), heroId));

    const auto handoverDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < handoverDeadline &&
           (dstDs.GetWorld()->GetActorByUuid(heroId) == nullptr ||
            srcDs.GetWorld()->GetActorByUuid(heroId) != nullptr || !IsValid(resumedSession))) {
        srcDs.Step(1.0 / 30.0);
        dstDs.Step(1.0 / 30.0);
        cliHost.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    EXPECT_TRUE(redirected);
    EXPECT_EQ(resumedSession, initialSession);
    EXPECT_EQ(srcDs.GetWorld()->GetActorByUuid(heroId), nullptr);
    Actor *heroB = dstDs.GetWorld()->GetActorByUuid(heroId);
    ASSERT_NE(heroB, nullptr);
    ASSERT_NE(heroB->GetComponent<SimpleRotateComponent>(), nullptr);
    EXPECT_FLOAT_EQ(heroB->GetComponent<SimpleRotateComponent>()->GetSpeed(), 19.5f);
    ASSERT_NE(heroB->GetComponent<NetIdentityComponent>(), nullptr);
    EXPECT_EQ(heroB->GetComponent<NetIdentityComponent>()->GetOwnerSession(), initialSession);
    EXPECT_EQ(heroB->GetComponent<NetIdentityComponent>()->GetArchetypeTag(), 88u);

    cliHost.Stop();
    cliBackend.Shutdown();
    srcDs.Stop();
    dstDs.Stop();
}
