//
// Created on 2026/12/13.
//

#include <dedicated_server/DedicatedServerHost.h>

#include <core/async/ThreadPool.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/World.h>
#include <network/NetworkHost.h>
#include <network/asio/AsioControlServer.h>
#include <network/asio/AsioTcpTlsBackend.h>
#include <network/asio/AsioWebSocketBackend.h>
#include <network/cluster/ClusterNode.h>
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

#include <algorithm>
#include <chrono>
#include <span>

namespace sky::net {

    DedicatedServerHost::DedicatedServerHost(const DedicatedServerConfig &inConfig) : config(inConfig) {}

    DedicatedServerHost::~DedicatedServerHost()
    {
        Stop();
    }

    bool DedicatedServerHost::Start()
    {
        if (running) {
            return true;
        }
        // Ensure framework core component reflection metadata is initialized before source registration.
        (void)SerializationContext::Get();

        world.reset(World::CreateWorld());
        if (!world) {
            return false;
        }

        if (config.gameBackendFactory) {
            gameTransport = config.gameBackendFactory();
        } else if (config.gameBackend == DedicatedGameBackend::Gns) {
#ifdef SKY_DEDICATED_SERVER_GNS
            gameTransport = std::make_unique<GnsBackend>();
#else
            Stop();
            return false;
#endif
        } else if (config.gameBackend == DedicatedGameBackend::WebSocket) {
            AsioWebSocketConfig wsCfg = config.wsConfig;
            if (config.ioLaneCount > 1u && wsCfg.ioLaneCount <= 1u) {
                wsCfg.ioLaneCount = config.ioLaneCount;
            }
            gameTransport = std::make_unique<AsioWebSocketBackend>(wsCfg);
        } else {
            gameTransport = std::make_unique<EnetBackend>();
        }
        if (!gameTransport || !gameTransport->Init()) {
            Stop();
            return false;
        }

        NetworkWorldSessionConfig sessionCfg;
        sessionCfg.server            = true;
        sessionCfg.requireEncryption = config.requireEncryption;
        sessionCfg.enableCompression = config.enableCompression;
        sessionCfg.tickRateHz        = config.tickRateHz;
        sessionCfg.maxConnections    = config.maxConnections;
        sessionCfg.ioLaneCount       = config.ioLaneCount > 0u ? config.ioLaneCount : 1u;
        sessionCfg.aoiCellSize       = config.aoiCellSize;
        sessionCfg.aoiEnterRadius    = config.aoiEnterRadius;
        sessionCfg.aoiExitRadius     = config.aoiExitRadius;
        sessionCfg.bindAddress       = config.gameBindAddress;
        sessionCfg.keyRing           = config.keyRing;
        if (!worldSession.Start(*world, sessionCfg, gameTransport.get(), true)) {
            Stop();
            return false;
        }
        if (config.workerThreads > 1u && worldSession.GetReplicationHost() != nullptr) {
            workerPool = std::make_unique<sky::ThreadPool>(config.workerThreads);
            worldSession.GetReplicationHost()->SetWorkerPool(workerPool.get());
        }

        NetworkHost *gameHost = worldSession.GetHost();
        controlService        = std::make_unique<ControlPlaneService>(*gameHost, config.healthTimeoutMs);
        if (!config.adminBearerToken.empty()) {
            controlService->SetAdminBearerToken(config.adminBearerToken);
        }
        controlService->NotifyTick(gameHost->Now());
        controlService->SetReady(true);

        if (!config.controlBindAddress.empty()) {
            controlServer = std::make_unique<AsioControlServer>(*controlService);
            const NetworkAddress ctrlAddr = NetworkAddress::Parse(config.controlBindAddress);
            if (!ctrlAddr.IsValid() || !controlServer->Start(ctrlAddr)) {
                Stop();
                return false;
            }
        }

        clusterBackend = std::make_unique<AsioTcpTlsBackend>(config.clusterTls);
        if (!clusterBackend->Init()) {
            Stop();
            return false;
        }
        const bool clusterIsServer = !config.clusterBindAddress.empty();
        NetworkHostConfig clusterCfg;
        clusterCfg.role = clusterIsServer ? NetworkRole::Server : NetworkRole::Client;
        clusterHost     = std::make_unique<NetworkHost>(clusterCfg);
        clusterHost->SetServer(clusterIsServer);
        if (!clusterHost->AttachBackend(clusterCfg.role, clusterBackend.get()) || !clusterHost->Start()) {
            Stop();
            return false;
        }
        if (clusterIsServer) {
            const NetworkAddress clusterAddr = NetworkAddress::Parse(config.clusterBindAddress);
            if (!clusterAddr.IsValid()) {
                Stop();
                return false;
            }
            clusterListener = clusterHost->Listen(clusterAddr);
            if (clusterListener == nullptr) {
                Stop();
                return false;
            }
        }
        aliveToken  = std::make_shared<bool>(true);
        clusterNode = std::make_unique<ClusterNode>(*clusterHost);
        clusterNode->BindKeyRingSync(*gameHost);
        clusterNode->BindSessionRevocation(*gameHost);
        clusterNode->BindEntityHandover([this](ConnectionId, const EntityHandoverPacket &packet) -> ClusterStatus {
            if (!world || worldSession.GetSource() == nullptr || worldSession.GetWorldHost() == nullptr) {
                return ClusterStatus::Rejected;
            }
            Uuid actorUuid{};
            actorUuid.word[0] = packet.uuidWord0;
            actorUuid.word[1] = packet.uuidWord1;
            Actor *actor      = world->GetActorByUuid(actorUuid);
            if (actor == nullptr) {
                actor = world->CreateActor(actorUuid);
            }
            if (actor == nullptr) {
                return ClusterStatus::Rejected;
            }
            auto *identity = actor->GetComponent<NetIdentityComponent>();
            if (identity == nullptr) {
                identity = actor->AddComponent<NetIdentityComponent>();
            }
            if (identity != nullptr) {
                identity->SetNetRole(NetAuthorityRole::Authority);
                identity->SetOwnerSession(packet.ownerSession);
                identity->SetArchetypeTag(packet.archetypeTag);
            }
            if (!packet.stateBlob.empty() && !worldSession.GetSource()->RestoreActorState(actorUuid, packet.stateBlob)) {
                return ClusterStatus::InvalidFrame;
            }
            worldSession.GetWorldHost()->BroadcastActorSpawn(actorUuid, packet.archetypeTag, packet.ownerSession);
            return ClusterStatus::Ok;
        });

        running = true;
        return true;
    }

    bool DedicatedServerHost::HandoverActorToPeer(ConnectionId clusterPeer, const NetworkAddress &targetGameAddress,
                                                  const Uuid &actorUuid, uint32_t timeoutMs)
    {
        if (!running || !clusterNode || !world || worldSession.GetSource() == nullptr) {
            return false;
        }
        Actor *actor = world->GetActorByUuid(actorUuid);
        if (actor == nullptr) {
            return false;
        }
        EntityHandoverPacket packet;
        packet.uuidWord0 = actorUuid.word[0];
        packet.uuidWord1 = actorUuid.word[1];
        if (const auto *identity = actor->GetComponent<NetIdentityComponent>()) {
            packet.ownerSession = identity->GetOwnerSession();
            packet.archetypeTag = identity->GetArchetypeTag();
        }
        if (!worldSession.GetSource()->CaptureActorState(actorUuid, packet.stateBlob)) {
            return false;
        }
        const SessionId ownerSession = packet.ownerSession;
        const std::weak_ptr<bool> weakAlive = aliveToken;
        const uint64_t reqId = clusterNode->SendEntityHandover(
            clusterPeer, packet, timeoutMs,
            [this, weakAlive, actorUuid, ownerSession, targetGameAddress](ClusterStatus status,
                                                                          std::span<const uint8_t>) {
                if (weakAlive.expired() || !running || status != ClusterStatus::Ok) {
                    return;
                }
                if (worldSession.GetWorldHost() != nullptr) {
                    worldSession.GetWorldHost()->BroadcastActorDespawn(actorUuid);
                }
                if (world) {
                    if (Actor *live = world->GetActorByUuid(actorUuid)) {
                        auto detached = world->DetachFromWorld(live);
                        (void)detached;
                    }
                }
                if (IsValid(ownerSession) && targetGameAddress.IsValid() && worldSession.GetHost() != nullptr) {
                    const ConnectionId ownerConn = worldSession.GetHost()->GetConnection(ownerSession);
                    if (IsValid(ownerConn)) {
                        worldSession.GetHost()->RedirectTo(ownerConn, targetGameAddress);
                    }
                }
            });
        return reqId != 0u;
    }

    void DedicatedServerHost::Step(double deltaSeconds)
    {
        if (!running) {
            return;
        }
        const auto tickStart = std::chrono::steady_clock::now();

        if (controlServer) {
            controlServer->Poll(0);
        }
        if (clusterHost) {
            clusterHost->Update();
        }
        if (clusterNode) {
            clusterNode->Update();
        }
        worldSession.PreWorldTick();
        if (world) {
            world->Tick(static_cast<float>(deltaSeconds));
        }
        worldSession.PostWorldTick(deltaSeconds, true);

        if (controlService && worldSession.GetHost() != nullptr) {
            const double tickMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tickStart).count();
            controlService->NotifyTick(worldSession.GetHost()->Now());
            ControlAppMetrics metrics;
            metrics.tickDurationMs     = tickMs;
            metrics.replicatedEntities = world ? static_cast<uint32_t>(world->GetActors().size()) : 0u;
            metrics.workerThreads      = workerPool ? workerPool->GetThreadCount() : 1u;
            if (const auto *rpc = worldSession.GetRpcHost()) {
                metrics.rpcSent     = rpc->GetStats().sent;
                metrics.rpcReceived = rpc->GetStats().received;
                metrics.rpcRejected = rpc->GetStats().rejected;
            }
            const NetworkHostStats hostStats = worldSession.GetHost()->GetStats();
            for (uint32_t l = 0; l < hostStats.laneCount; ++l) {
                metrics.maxLaneQueueDepth = std::max(metrics.maxLaneQueueDepth, hostStats.lanes[l].queuedInbound);
            }
            controlService->UpdateAppMetrics(metrics);
        }
    }

    void DedicatedServerHost::Stop()
    {
        running = false;
        aliveToken.reset();
        if (controlServer) {
            controlServer->Stop();
            controlServer.reset();
        }
        controlService.reset();
        clusterNode.reset();
        if (clusterListener != nullptr) {
            clusterListener->Close();
            clusterListener = nullptr;
        }
        if (clusterHost) {
            clusterHost->Stop();
            clusterHost.reset();
        }
        if (clusterBackend) {
            clusterBackend->Shutdown();
            clusterBackend.reset();
        }
        worldSession.Stop();
        workerPool.reset();
        if (gameTransport) {
            gameTransport->Shutdown();
            gameTransport.reset();
        }
        world.reset();
    }

} // namespace sky::net
