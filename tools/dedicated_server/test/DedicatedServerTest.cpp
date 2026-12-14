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
