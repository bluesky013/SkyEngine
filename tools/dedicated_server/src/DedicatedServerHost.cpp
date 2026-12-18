//
// Created on 2026/12/13.
//

#include <dedicated_server/DedicatedServerHost.h>

#include <dedicated_server/cluster/ClusterNode.h>
#include <dedicated_server/control/ControlPlaneService.h>
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
#include <dedicated_server/control/AsioControlServer.h>
#endif

#include <core/async/ThreadPool.h>
#include <framework/world/Actor.h>
#include <framework/world/World.h>
#include <network/NetworkHost.h>
#include <network/TransportRegistry.h>
#include <network/replication/ReplicationHost.h>
#include <network/world/ActorReplicationSource.h>
#include <network/world/NetIdentityComponent.h>
#include <network/world/NetworkRpcHost.h>
#include <network/world/NetworkWorldHost.h>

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

        world.reset(World::CreateWorld());
        if (!world) {
            return false;
        }
        world->StartSimulation();

        if (config.gameTransportFactory) {
            gameTransport = config.gameTransportFactory();
            if (!gameTransport || !gameTransport->Init()) {
                Stop();
                return false;
            }
        } else {
            TransportConfig transportCfg = config.gameTransportConfig;
            if (config.ioLaneCount > 1u && transportCfg.ioLaneCount <= 1u) {
                transportCfg.ioLaneCount = config.ioLaneCount;
            }
            const std::string name =
                !config.gameTransportName.empty()
                    ? config.gameTransportName
                    : TransportRegistry::Get().FindDefault(config.requireEncryption, false);
            gameTransport = TransportRegistry::Get().Create(name.empty() ? "loopback" : name, transportCfg);
            if (!gameTransport) {
                Stop();
                return false;
            }
        }

        NetworkWorldSessionConfig sessionCfg;
        sessionCfg.server            = true;
        sessionCfg.requireEncryption = config.requireEncryption;
        sessionCfg.enableCompression = config.enableCompression;
        sessionCfg.tickRateHz        = config.tickRateHz > 0u ? config.tickRateHz : 30u;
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
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
            controlServer                 = std::make_unique<AsioControlServer>(*controlService);
            const NetworkAddress ctrlAddr = NetworkAddress::Parse(config.controlBindAddress);
            if (!ctrlAddr.IsValidBind() || !controlServer->Start(ctrlAddr)) {
                Stop();
                return false;
            }
#else
            Stop();
            return false;
#endif
        }

        if (config.clusterTransportFactory) {
            clusterTransport = config.clusterTransportFactory();
            if (!clusterTransport || !clusterTransport->Init()) {
                Stop();
                return false;
            }
        } else {
            std::string clusterName = config.clusterTransportName;
            if (clusterName.empty()) {
                clusterName = TransportRegistry::Get().Has("tcp") ? "tcp" : "loopback";
            }
            clusterTransport = TransportRegistry::Get().Create(clusterName, config.clusterTransportConfig);
            if (!clusterTransport) {
                Stop();
                return false;
            }
        }

        const bool        clusterIsServer = !config.clusterBindAddress.empty();
        NetworkHostConfig clusterCfg;
        clusterCfg.role              = NetworkRole::Cluster;
        clusterCfg.requireEncryption = config.requireEncryption;
        clusterHost                  = std::make_unique<NetworkHost>(clusterCfg);
        clusterHost->SetServer(clusterIsServer);
        if (!clusterHost->AttachTransport(NetworkRole::Cluster, clusterTransport.get()) || !clusterHost->Start()) {
            Stop();
            return false;
        }
        if (clusterIsServer) {
            const NetworkAddress clusterAddr = NetworkAddress::Parse(config.clusterBindAddress);
            if (!clusterAddr.IsValidBind() || !clusterHost->Listen(clusterAddr)) {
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
            if (world->GetActorByUuid(actorUuid) != nullptr) {
                return ClusterStatus::Rejected;
            }
            Actor *actor = world->CreateActor(actorUuid);
            if (actor == nullptr) {
                return ClusterStatus::Rejected;
            }
            if (!packet.stateBlob.empty() && !worldSession.GetSource()->RestoreActorState(actorUuid, packet.stateBlob)) {
                auto detached = world->DetachFromWorld(actor);
                (void)detached;
                return ClusterStatus::InvalidFrame;
            }
            // Enforce authoritative handover identity after state restoration so stale blob fields cannot override it.
            auto *identity = actor->GetComponent<NetIdentityComponent>();
            if (identity == nullptr) {
                identity = actor->AddComponent<NetIdentityComponent>();
            }
            if (identity != nullptr) {
                identity->SetNetRole(NetAuthorityRole::Authority);
                identity->SetOwnerSession(packet.ownerSession);
                identity->SetArchetypeTag(packet.archetypeTag);
            }
            worldSession.GetWorldHost()->BroadcastActorSpawn(actorUuid, packet.archetypeTag, packet.ownerSession);
            return ClusterStatus::Ok;
        });

        running = true;
        return true;
    }

    NetworkAddress DedicatedServerHost::GetClusterBoundAddress() const
    {
        return clusterHost ? clusterHost->GetListenAddress() : NetworkAddress{};
    }

    bool DedicatedServerHost::HandoverActorToPeer(ConnectionId clusterPeer, const NetworkAddress &targetGameAddress,
                                                  const Uuid &actorUuid, uint32_t timeoutMs)
    {
        if (!running || !clusterNode || !clusterHost || !clusterHost->IsAuthenticated(clusterPeer) || !world ||
            worldSession.GetSource() == nullptr) {
            return false;
        }
        if (std::find(inFlightHandovers.begin(), inFlightHandovers.end(), actorUuid) != inFlightHandovers.end()) {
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
        if (IsValid(packet.ownerSession) && !targetGameAddress.IsValid()) {
            return false;
        }
        if (!worldSession.GetSource()->CaptureActorState(actorUuid, packet.stateBlob)) {
            return false;
        }

        inFlightHandovers.push_back(actorUuid);
        const SessionId           ownerSession = packet.ownerSession;
        const std::weak_ptr<bool> weakAlive    = aliveToken;
        const uint64_t            reqId        = clusterNode->SendEntityHandover(
            clusterPeer, packet, timeoutMs,
            [this, weakAlive, actorUuid, ownerSession, targetGameAddress](ClusterStatus status,
                                                                          std::span<const uint8_t>) {
                if (weakAlive.expired()) {
                    return;
                }
                inFlightHandovers.erase(
                    std::remove(inFlightHandovers.begin(), inFlightHandovers.end(), actorUuid),
                    inFlightHandovers.end());
                if (!running || status != ClusterStatus::Ok) {
                    return;
                }
                Actor *live = world ? world->GetActorByUuid(actorUuid) : nullptr;
                if (live == nullptr) {
                    return;
                }
                if (worldSession.GetWorldHost() != nullptr) {
                    worldSession.GetWorldHost()->BroadcastActorDespawn(actorUuid);
                }
                auto detached = world->DetachFromWorld(live);
                (void)detached;
                if (IsValid(ownerSession) && targetGameAddress.IsValid() && worldSession.GetHost() != nullptr) {
                    const ConnectionId ownerConn = worldSession.GetHost()->GetConnection(ownerSession);
                    if (IsValid(ownerConn)) {
                        (void)worldSession.GetHost()->RedirectTo(ownerConn, targetGameAddress);
                    }
                }
            });
        if (reqId == 0u) {
            inFlightHandovers.erase(
                std::remove(inFlightHandovers.begin(), inFlightHandovers.end(), actorUuid),
                inFlightHandovers.end());
            return false;
        }
        return true;
    }

    void DedicatedServerHost::Step(double deltaSeconds)
    {
        if (!running) {
            return;
        }
        const auto tickStart = std::chrono::steady_clock::now();

#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
        if (controlServer) {
            controlServer->Poll(0);
        }
#endif
        if (controlService) {
            controlService->DrainPendingCommands();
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
            const uint32_t         laneCount = std::min<uint32_t>(hostStats.laneCount, NETWORK_MAX_LANES);
            for (uint32_t l = 0; l < laneCount; ++l) {
                metrics.maxLaneQueueDepth = std::max(metrics.maxLaneQueueDepth, hostStats.lanes[l].queuedInbound);
            }
            controlService->UpdateAppMetrics(metrics);
        }
    }

    void DedicatedServerHost::Stop()
    {
        running = false;
        aliveToken.reset();
        inFlightHandovers.clear();
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
        if (controlServer) {
            controlServer->Stop();
            controlServer.reset();
        }
#endif
        controlService.reset();
        clusterNode.reset();
        if (clusterHost) {
            clusterHost->StopListen();
            clusterHost->Stop();
            clusterHost.reset();
        }
        if (clusterTransport) {
            clusterTransport->Shutdown();
            clusterTransport.reset();
        }
        worldSession.Stop();
        workerPool.reset();
        if (gameTransport) {
            gameTransport->Shutdown();
            gameTransport.reset();
        }
        if (world) {
            world->StopSimulation();
            world.reset();
        }
    }

} // namespace sky::net
