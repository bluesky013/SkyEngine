//
// Created on 2026/12/13.
//

#include <dedicated_server/DedicatedServerHost.h>
#include <dedicated_server/cluster/ClusterNode.h>
#include <dedicated_server/control/ControlPlaneService.h>
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
#include <dedicated_server/control/AsioControlServer.h>
#endif

#include <framework/serialization/SerializationContext.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <network/LoopbackTransport.h>
#include <network/NetworkHost.h>
#include <network/TransportRegistry.h>
#include <network/replication/ReplicationHost.h>
#include <network/world/ActorReplicationSource.h>
#include <network/world/NetIdentityComponent.h>
#include <network/world/NetworkWorldHost.h>

#include <atomic>
#include <chrono>
#include <gtest/gtest.h>
#include <thread>

using namespace sky;
using namespace sky::net;

namespace {

    constexpr ReplicationTypeId ROTATE_REPL_TYPE = 501;

} // namespace

#ifdef SKY_DEDICATED_SERVER_UDP
TEST(DedicatedServerTest, TwoUdpInstancesGracefulDrainAndRedirectHandover)
{
    ASSERT_TRUE(TransportRegistry::Get().Has("udp"));

    ResumeKeyRing sharedRing;
    ASSERT_TRUE(sharedRing.AddKey(10u, ResumeKeyRing::DeriveKeyFromSeed(0xD500112233445566ull), 0, true));

    DedicatedServerConfig oldCfg;
    oldCfg.gameTransportName = "udp";
    oldCfg.gameBindAddress   = "127.0.0.1:0";
    oldCfg.adminBearerToken  = "ds-admin-token";
    oldCfg.tickRateHz        = 30;
    oldCfg.keyRing           = sharedRing;
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
    oldCfg.controlBindAddress = "127.0.0.1:0";
#endif

    DedicatedServerConfig newCfg;
    newCfg.gameTransportName = "udp";
    newCfg.gameBindAddress   = "127.0.0.1:0";
    newCfg.adminBearerToken  = "ds-admin-token";
    newCfg.tickRateHz        = 30;
    newCfg.keyRing           = sharedRing;

    DedicatedServerHost oldDs(oldCfg);
    DedicatedServerHost newDs(newCfg);
    ASSERT_TRUE(oldDs.Start());
    ASSERT_TRUE(newDs.Start());

    const NetworkAddress oldGameAddr = oldDs.GetGameBoundAddress();
    const NetworkAddress newGameAddr = newDs.GetGameBoundAddress();
    ASSERT_TRUE(oldGameAddr.IsValid());
    ASSERT_TRUE(newGameAddr.IsValid());

    const Uuid rotateTypeId = TypeInfoObj<SimpleRotateComponent>::Get()->RtInfo()->registeredId;
    oldDs.GetReplicationSource()->RegisterComponent(rotateTypeId, ROTATE_REPL_TYPE);
    newDs.GetReplicationSource()->RegisterComponent(rotateTypeId, ROTATE_REPL_TYPE);

    TransportPtr clientTransport = TransportRegistry::Get().Create("udp");
    ASSERT_TRUE(clientTransport != nullptr);
    NetworkHostConfig clientCfg;
    clientCfg.role = NetworkRole::Client;
    NetworkHost clientHost(clientCfg);
    ASSERT_TRUE(clientHost.AttachTransport(NetworkRole::Client, clientTransport.get()));

    std::unique_ptr<World> clientWorld(World::CreateWorld());
    ActorReplicationSource clientSource(*clientWorld);
    clientSource.RegisterComponent(TypeInfo<TransformComponent>::RegisteredId(), BUILTIN_REPL_TYPE_TRANSFORM);
    clientSource.RegisterComponent(TypeInfo<NetIdentityComponent>::RegisteredId(), BUILTIN_REPL_TYPE_NET_IDENTITY);
    clientSource.RegisterDynamicComponent(BUILTIN_REPL_TYPE_DYNAMIC);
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

    clientHost.Connect(oldGameAddr);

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

    const Uuid actorId  = Uuid::CreateWithSeed(424242);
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

    const std::string drainBody = "{\"timeoutMs\":3000,\"target\":\"" + newGameAddr.ToString() + "\"}";
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
    std::atomic<bool>   httpDone{false};
    ControlHttpResponse readyBefore;
    ControlHttpResponse metricsResp;
    ControlHttpResponse drainResp;
    ControlHttpResponse readyAfter;

    std::thread orchestrator([&]() {
        const NetworkAddress oldCtrl = oldDs.GetControlServer()->GetBoundAddress();
        AsioControlServer::SendHttpRequest(oldCtrl, {"GET", "/readyz", "", ""}, readyBefore);
        AsioControlServer::SendHttpRequest(oldCtrl, {"GET", "/metrics", "", ""}, metricsResp);
        AsioControlServer::SendHttpRequest(
            oldCtrl, {"POST", "/admin/drain", "", drainBody, "Bearer ds-admin-token"}, drainResp);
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
#else
    const ControlHttpResponse drainResp = oldDs.GetControlService()->HandleRequest(
        {"POST", "/admin/drain", "", drainBody, "Bearer ds-admin-token"});
    EXPECT_EQ(drainResp.statusCode, 200u);

    const auto handoverDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < handoverDeadline &&
           (!IsValid(handedOverSession) || oldDs.GetGameHost()->GetLifecycleState() != NetworkLifecycle::Closed)) {
        pumpAll(1);
    }
#endif

    EXPECT_TRUE(redirected);
    EXPECT_EQ(handedOverSession, initialSession);
    EXPECT_EQ(newDs.GetGameHost()->GetStats().activeConnections, 1u);
    EXPECT_EQ(oldDs.GetGameHost()->GetLifecycleState(), NetworkLifecycle::Closed);
}
#endif

TEST(DedicatedServerTest, BidirectionalClusterMeshAndSeamlessActorHandover)
{
    ResumeKeyRing sharedRing;
    ASSERT_TRUE(sharedRing.AddKey(1, ResumeKeyRing::DeriveKeyFromSeed(0x55AA55AA12345678ull), 0, true));

    LoopbackHub clusterHub;
    LoopbackHub gameHub;

    // Both servers listen on cluster ports AND Server A initiates outbound connection to Server B (bidirectional mesh!).
    DedicatedServerConfig dstCfg;
#ifdef SKY_DEDICATED_SERVER_UDP
    dstCfg.gameTransportName          = "udp";
    dstCfg.gameBindAddress            = "127.0.0.1:0";
#else
    dstCfg.gameTransportName          = "loopback";
    dstCfg.gameTransportConfig.hub    = &gameHub;
    dstCfg.gameBindAddress            = "loopback:39845";
#endif
    dstCfg.clusterTransportName       = "loopback";
    dstCfg.clusterTransportConfig.hub = &clusterHub;
    dstCfg.clusterBindAddress         = "loopback:39745";
    dstCfg.workerThreads              = 2;
    dstCfg.enableCompression          = true;
    dstCfg.keyRing                    = sharedRing;
    DedicatedServerHost dstDs(dstCfg);
    ASSERT_TRUE(dstDs.Start());
    ASSERT_NE(dstDs.GetWorkerPool(), nullptr);
    ASSERT_NE(dstDs.GetRpcHost(), nullptr);

    DedicatedServerConfig srcCfg;
#ifdef SKY_DEDICATED_SERVER_UDP
    srcCfg.gameTransportName          = "udp";
    srcCfg.gameBindAddress            = "127.0.0.1:0";
#else
    srcCfg.gameTransportName          = "loopback";
    srcCfg.gameTransportConfig.hub    = &gameHub;
    srcCfg.gameBindAddress            = "loopback:39844";
#endif
    srcCfg.clusterTransportName       = "loopback";
    srcCfg.clusterTransportConfig.hub = &clusterHub;
    srcCfg.clusterBindAddress         = "loopback:39744"; // Also listening!
    srcCfg.workerThreads              = 2;
    srcCfg.enableCompression          = true;
    srcCfg.keyRing                    = sharedRing;
    DedicatedServerHost srcDs(srcCfg);
    ASSERT_TRUE(srcDs.Start());

    const Uuid rotTypeId = TypeInfoObj<SimpleRotateComponent>::Get()->RtInfo()->registeredId;
    srcDs.GetReplicationSource()->RegisterComponent(rotTypeId, ROTATE_REPL_TYPE);
    dstDs.GetReplicationSource()->RegisterComponent(rotTypeId, ROTATE_REPL_TYPE);

    bool         clusterReady = false;
    ConnectionId clusterConn  = INVALID_CONNECTION_ID;
    srcDs.GetClusterHost()->AddConnectObserver([&](ConnectionId id) {
        clusterConn  = id;
        clusterReady = true;
    });
    ASSERT_TRUE(IsValid(srcDs.GetClusterHost()->Connect(NetworkAddress::Parse("loopback:39745"))));

#ifdef SKY_DEDICATED_SERVER_UDP
    TransportPtr cliTransport = TransportRegistry::Get().Create("udp");
#else
    TransportConfig cliGameCfg;
    cliGameCfg.hub            = &gameHub;
    TransportPtr cliTransport = TransportRegistry::Get().Create("loopback", cliGameCfg);
#endif
    ASSERT_TRUE(cliTransport != nullptr);
    NetworkHostConfig cliCfg;
    cliCfg.role = NetworkRole::Client;
    NetworkHost cliHost(cliCfg);
    ASSERT_TRUE(cliHost.AttachTransport(NetworkRole::Client, cliTransport.get()));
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
    ASSERT_TRUE(IsValid(cliHost.Connect(srcDs.GetGameBoundAddress())));

    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < readyDeadline &&
           (!clusterReady || !srcDs.GetClusterHost()->IsAuthenticated(clusterConn) || !IsValid(initialSession))) {
        srcDs.Step(1.0 / 30.0);
        dstDs.Step(1.0 / 30.0);
        cliHost.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(clusterReady);
    ASSERT_TRUE(srcDs.GetClusterHost()->IsAuthenticated(clusterConn));
    ASSERT_TRUE(IsValid(initialSession));

    const std::string prom = srcDs.GetControlService()->FormatPrometheusMetrics();
    EXPECT_NE(prom.find("sky_net_worker_threads 2"), std::string::npos);
    EXPECT_NE(prom.find("sky_net_rpc_sent_total "), std::string::npos);
    EXPECT_NE(prom.find("sky_net_pool_hits_total "), std::string::npos);

    const Uuid heroId = Uuid::CreateWithSeed(991122);
    Actor     *heroA  = srcDs.GetWorld()->CreateActor(heroId);
    auto      *rotA   = heroA->AddComponent<SimpleRotateComponent>();
    rotA->SetSpeed(19.5f);
    auto *identA = heroA->AddComponent<NetIdentityComponent>();
    identA->SetNetRole(NetAuthorityRole::Authority);
    identA->SetOwnerSession(initialSession);
    identA->SetArchetypeTag(88u);

    ASSERT_TRUE(srcDs.HandoverActorToPeer(clusterConn, dstDs.GetGameBoundAddress(), heroId));
    // Duplicate concurrent handover for the same actor must be rejected.
    EXPECT_FALSE(srcDs.HandoverActorToPeer(clusterConn, dstDs.GetGameBoundAddress(), heroId));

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
    srcDs.Stop();
    dstDs.Stop();
}

#ifdef SKY_DEDICATED_SERVER_STREAM
TEST(DedicatedServerTest, WebSocketTransportFactoryWorksViaRegistry)
{
    ASSERT_TRUE(TransportRegistry::Get().Has("ws"));

    DedicatedServerConfig cfg;
    cfg.gameTransportName = "ws";
    cfg.gameBindAddress   = "127.0.0.1:0";
    DedicatedServerHost ds(cfg);
    ASSERT_TRUE(ds.Start());

    TransportPtr cliTransport = TransportRegistry::Get().Create("ws");
    ASSERT_TRUE(cliTransport != nullptr);
    NetworkHost client(NetworkHostConfig{});
    ASSERT_TRUE(client.AttachTransport(NetworkRole::Client, cliTransport.get()));
    ASSERT_TRUE(client.Start());
    bool clientConnected = false;
    client.AddConnectObserver([&](ConnectionId) { clientConnected = true; });
    client.Connect(ds.GetGameBoundAddress());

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
    ds.Stop();
}
#endif
