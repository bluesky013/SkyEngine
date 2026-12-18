//
// Created on 2026/12/14.
//

#include <network/world/NetworkWorldSession.h>

#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <network/NetworkHost.h>
#include <network/TransportRegistry.h>
#include <network/replication/ReplicationHost.h>
#include <network/replication/SpatialInterest.h>
#include <network/world/ActorReplicationSource.h>
#include <network/world/DynamicReplicatedComponent.h>
#include <network/world/NetIdentityComponent.h>
#include <network/world/NetworkRpcHost.h>
#include <network/world/NetworkWorldHost.h>

#include <algorithm>

namespace sky::net {

    NetworkWorldSession::NetworkWorldSession() = default;

    NetworkWorldSession::~NetworkWorldSession() { Stop(); }

    bool NetworkWorldSession::Start(World &world, const NetworkWorldSessionConfig &config, ITransport *externalTransport,
                                    bool requireBoundEndpoint)
    {
        Stop();
        boundWorld   = &world;
        activeConfig = config;
        if (config.aoiEnterRadius > 0.0f) {
            spatialIndex = std::make_unique<UniformGridInterestIndex>(config.aoiCellSize);
        }

        NetworkHostConfig hostConfig;
        hostConfig.role              = config.server ? NetworkRole::Server : NetworkRole::Client;
        hostConfig.requireEncryption = config.requireEncryption;
        hostConfig.laneCount         = config.ioLaneCount > 0u ? config.ioLaneCount : 1u;
        host                         = std::make_unique<NetworkHost>(hostConfig);
        host->SetServer(config.server);
        if (config.keyRing.KeyCount() > 0u) {
            if (!host->SetKeyRing(config.keyRing)) {
                Stop();
                return false;
            }
        }

        const NetworkRole role = config.server ? NetworkRole::Server : NetworkRole::Client;
        bool              hasTransport = false;
        if (externalTransport != nullptr) {
            if (!host->AttachTransport(role, externalTransport)) {
                Stop();
                return false;
            }
            hasTransport = true;
        } else {
            std::string chosen = config.transportName;
            if (chosen.empty()) {
                chosen = TransportRegistry::Get().FindDefault(config.requireEncryption, false);
                if (chosen.empty()) {
                    chosen = "loopback";
                }
            }
            TransportConfig tCfg = config.transportConfig;
            if (config.ioLaneCount > 1u && tCfg.ioLaneCount <= 1u) {
                tCfg.ioLaneCount = config.ioLaneCount;
            }
            TransportPtr created = TransportRegistry::Get().Create(chosen, tCfg);
            if (created) {
                if (!host->AttachOwnedTransport(role, std::move(created))) {
                    Stop();
                    return false;
                }
                hasTransport = true;
            }
        }

        if (hasTransport) {
            if (config.ioLaneCount > 1u) {
                ITransport *t = host->GetTransport(role);
                if (t != nullptr && t->GetCaps().threading.supportsHostThread) {
                    host->SetThreadingModel(NetworkThreading::OwnedThread);
                }
            }
            if (!host->Start()) {
                Stop();
                return false;
            }
            if (config.server && !config.bindAddress.empty()) {
                const NetworkAddress bindAddr = NetworkAddress::Parse(config.bindAddress);
                if (!bindAddr.IsValidBind()) {
                    if (requireBoundEndpoint) {
                        Stop();
                        return false;
                    }
                } else if (!host->Listen(bindAddr, config.maxConnections)) {
                    if (requireBoundEndpoint) {
                        Stop();
                        return false;
                    }
                }
            } else if (!config.server && !config.connectAddress.empty()) {
                const NetworkAddress connAddr = NetworkAddress::Parse(config.connectAddress);
                if (!connAddr.IsValid()) {
                    if (requireBoundEndpoint) {
                        Stop();
                        return false;
                    }
                } else {
                    const ConnectionId cid = host->Connect(connAddr);
                    if (!IsValid(cid) && requireBoundEndpoint) {
                        Stop();
                        return false;
                    }
                }
            }
        } else if (requireBoundEndpoint) {
            Stop();
            return false;
        }

        source = std::make_unique<ActorReplicationSource>(world);
        source->SetSpatialIndex(spatialIndex.get());
        source->SetConnectionSessionResolver([rawHost = host.get()](ConnectionId id) {
            return rawHost != nullptr ? rawHost->GetSession(id) : INVALID_SESSION_ID;
        });
        if (config.autoRegisterBuiltinComponents) {
            source->RegisterComponent(TypeInfo<TransformComponent>::RegisteredId(), BUILTIN_REPL_TYPE_TRANSFORM);
            source->RegisterComponent(TypeInfo<NetIdentityComponent>::RegisteredId(), BUILTIN_REPL_TYPE_NET_IDENTITY);
            source->RegisterDynamicComponent(BUILTIN_REPL_TYPE_DYNAMIC);
        }

        ReplicationConfig replConfig;
        replConfig.tickRateHz        = config.tickRateHz > 0u ? config.tickRateHz : 30u;
        replConfig.enableCompression = config.enableCompression;
        replicationHost              = std::make_unique<ReplicationHost>(*host, *source, replConfig);
        replicationHost->SetServer(config.server);
        replicationHost->SetSpatialIndex(spatialIndex.get());

        worldHost = std::make_unique<NetworkWorldHost>(*host, world);
        worldHost->SetServer(config.server);

        rpcHost = std::make_unique<NetworkRpcHost>(*host, world);
        rpcHost->SetServer(config.server);

        disconnectObserver = host->AddDisconnectObserver([this](ConnectionId id, DisconnectReason) {
            connectionViewerActors.erase(id);
        });
        return true;
    }

    void NetworkWorldSession::Stop()
    {
        if (host && disconnectObserver != 0) {
            host->RemoveDisconnectObserver(disconnectObserver);
        }
        disconnectObserver = 0;
        connectionViewerActors.clear();
        rpcHost.reset();
        worldHost.reset();
        replicationHost.reset();
        source.reset();
        if (host) {
            host->StopListen();
            host->Stop();
            host.reset();
        }
        spatialIndex.reset();
        boundWorld = nullptr;
    }

    void NetworkWorldSession::OnWorldReset()
    {
        connectionViewerActors.clear();
        if (source) {
            source->ClearActors();
        }
        if (spatialIndex) {
            spatialIndex->Clear();
        }
        if (replicationHost) {
            replicationHost->ResetState();
        }
        if (worldHost) {
            worldHost->ClearWorldState();
        }
        if (rpcHost) {
            rpcHost->ClearActors();
        }
    }

    void NetworkWorldSession::PreWorldTick()
    {
        if (host) {
            host->Update();
        }
    }

    void NetworkWorldSession::SetConnectionViewerActor(ConnectionId id, const Uuid &actorUuid)
    {
        if (IsValid(id)) {
            connectionViewerActors[id] = actorUuid;
        }
    }

    void NetworkWorldSession::ClearConnectionViewerActor(ConnectionId id)
    {
        connectionViewerActors.erase(id);
        if (replicationHost) {
            replicationHost->ClearViewerInterest(id);
        }
    }

    NetworkAddress NetworkWorldSession::GetBoundAddress() const
    {
        return host ? host->GetListenAddress() : NetworkAddress{};
    }

    void NetworkWorldSession::SyncViewerInterests()
    {
        if (!activeConfig.server || !activeConfig.autoSyncViewerInterest || activeConfig.aoiEnterRadius <= 0.0f ||
            boundWorld == nullptr || host == nullptr || replicationHost == nullptr) {
            return;
        }
        const auto activeConns = host->GetActiveConnections();

        // Prune disconnected handles from connectionViewerActors so the map never leaks.
        for (auto it = connectionViewerActors.begin(); it != connectionViewerActors.end();) {
            const bool alive = std::find(activeConns.begin(), activeConns.end(), it->first) != activeConns.end();
            if (!alive) {
                it = connectionViewerActors.erase(it);
            } else {
                ++it;
            }
        }
        if (activeConns.empty()) {
            return;
        }

        std::unordered_map<uint64_t, Actor *> sessionOwnerActor;
        for (const auto &actor : boundWorld->GetActors()) {
            if (const auto *ident = actor->GetComponent<NetIdentityComponent>()) {
                const SessionId owner = ident->GetOwnerSession();
                if (IsValid(owner)) {
                    auto it = sessionOwnerActor.find(owner.value);
                    if (it == sessionOwnerActor.end() || actor->GetUuid() < it->second->GetUuid()) {
                        sessionOwnerActor[owner.value] = actor.get();
                    }
                }
            }
        }

        const float exitRadius = activeConfig.aoiExitRadius >= activeConfig.aoiEnterRadius
                                     ? activeConfig.aoiExitRadius
                                     : activeConfig.aoiEnterRadius;
        for (const ConnectionId conn : activeConns) {
            Actor     *viewerActor = nullptr;
            const auto explicitIt  = connectionViewerActors.find(conn);
            if (explicitIt != connectionViewerActors.end()) {
                viewerActor = boundWorld->GetActorByUuid(explicitIt->second);
            }
            if (viewerActor == nullptr) {
                const SessionId sess = host->GetSession(conn);
                if (IsValid(sess)) {
                    const auto ownerIt = sessionOwnerActor.find(sess.value);
                    if (ownerIt != sessionOwnerActor.end()) {
                        viewerActor = ownerIt->second;
                    }
                }
            }
            if (viewerActor != nullptr) {
                if (const auto *transform = viewerActor->GetComponent<TransformComponent>()) {
                    const Vector3 &pos = transform->GetWorldTransform().translation;
                    replicationHost->SetViewerInterest(
                        conn,
                        ViewerInterest{SpatialPosition{pos.x, pos.y, pos.z}, activeConfig.aoiEnterRadius, exitRadius});
                    continue;
                }
            }
            // Keep AoI enforced (only always-relevant entities visible) when the focal actor is absent.
            replicationHost->SetViewerInterest(conn, ViewerInterest{SpatialPosition{}, 0.0f, 0.0f});
        }
    }

    void NetworkWorldSession::PostWorldTick(double deltaSeconds, bool applyWorldOps)
    {
        if (applyWorldOps && worldHost) {
            worldHost->PostTickApply();
        }
        if (worldHost) {
            worldHost->PumpPendingSyncs();
        }
        if (source) {
            source->SyncSpatialPositions();
        }
        SyncViewerInterests();
        if (replicationHost) {
            replicationHost->Update(deltaSeconds);
        }
    }

    uint32_t NetworkWorldSession::PostTickApply()
    {
        return worldHost ? worldHost->PostTickApply() : 0u;
    }

} // namespace sky::net
