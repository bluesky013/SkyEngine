//
// Created on 2026/12/14.
//

#include <network/world/NetworkWorldSession.h>

#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <network/NetworkBackendRegistry.h>
#include <network/NetworkHost.h>
#include <network/replication/ReplicationHost.h>
#include <network/replication/SpatialInterest.h>
#include <network/world/ActorReplicationSource.h>
#include <network/world/NetIdentityComponent.h>
#include <network/world/NetworkRpcHost.h>
#include <network/world/NetworkWorldHost.h>

namespace sky::net {

    NetworkWorldSession::NetworkWorldSession() = default;

    NetworkWorldSession::~NetworkWorldSession()
    {
        Stop();
    }

    bool NetworkWorldSession::Start(World &world, const NetworkWorldSessionConfig &config, INetBackend *backend,
                                    bool requireBoundEndpoint)
    {
        Stop();
        boundWorld   = &world;
        activeConfig = config;
        spatialIndex = std::make_unique<UniformGridInterestIndex>(config.aoiCellSize);

        NetworkHostConfig hostConfig;
        hostConfig.role              = config.server ? NetworkRole::Server : NetworkRole::Client;
        hostConfig.requireEncryption = config.requireEncryption;
        hostConfig.laneCount         = config.ioLaneCount > 0u ? config.ioLaneCount : 1u;
        host = std::make_unique<NetworkHost>(hostConfig);
        host->SetServer(config.server);
        if (config.keyRing.KeyCount() > 0u) {
            host->SetKeyRing(config.keyRing);
        }

        const NetworkRole role = config.server ? NetworkRole::Server : NetworkRole::Client;
        INetBackend *resolved = backend != nullptr ? backend : NetworkBackendRegistry::Get().Get(role);
        if (resolved != nullptr) {
            if (!host->AttachBackend(role, resolved) || !host->Start()) {
                Stop();
                return false;
            }
            if (config.server && !config.bindAddress.empty()) {
                const NetworkAddress bindAddr = NetworkAddress::Parse(config.bindAddress);
                if (!bindAddr.IsValid()) {
                    if (requireBoundEndpoint) {
                        Stop();
                        return false;
                    }
                } else {
                    listener = host->Listen(bindAddr, config.maxConnections);
                    if (listener == nullptr && requireBoundEndpoint) {
                        Stop();
                        return false;
                    }
                }
            } else if (!config.server && !config.connectAddress.empty()) {
                host->Connect(NetworkAddress::Parse(config.connectAddress));
            }
        } else if (requireBoundEndpoint) {
            Stop();
            return false;
        }

        source = std::make_unique<ActorReplicationSource>(world);
        source->SetSpatialIndex(spatialIndex.get());

        ReplicationConfig replConfig;
        replConfig.tickRateHz        = config.tickRateHz > 0u ? config.tickRateHz : 30u;
        replConfig.enableCompression = config.enableCompression;
        replicationHost = std::make_unique<ReplicationHost>(*host, *source, replConfig);
        replicationHost->SetServer(config.server);
        replicationHost->SetSpatialIndex(spatialIndex.get());

        worldHost = std::make_unique<NetworkWorldHost>(*host, world);
        worldHost->SetServer(config.server);

        rpcHost = std::make_unique<NetworkRpcHost>(*host, world);
        rpcHost->SetServer(config.server);
        return true;
    }

    void NetworkWorldSession::Stop()
    {
        connectionViewerActors.clear();
        rpcHost.reset();
        worldHost.reset();
        replicationHost.reset();
        source.reset();
        if (listener != nullptr) {
            listener->Close();
            listener = nullptr;
        }
        if (host) {
            host->Stop();
            host.reset();
        }
        spatialIndex.reset();
        boundWorld = nullptr;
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

    void NetworkWorldSession::SyncViewerInterests()
    {
        if (!activeConfig.server || !activeConfig.autoSyncViewerInterest || activeConfig.aoiEnterRadius <= 0.0f ||
            boundWorld == nullptr || host == nullptr || replicationHost == nullptr) {
            return;
        }
        const auto activeConns = host->GetActiveConnections();
        if (activeConns.empty()) {
            return;
        }

        // Index first owned actor per session once per tick (O(Actors)) instead of O(Conns * Actors).
        std::unordered_map<uint64_t, Actor *> sessionOwnerActor;
        for (const auto &actor : boundWorld->GetActors()) {
            if (const auto *ident = actor->GetComponent<NetIdentityComponent>()) {
                const SessionId owner = ident->GetOwnerSession();
                if (IsValid(owner) && sessionOwnerActor.find(owner.value) == sessionOwnerActor.end()) {
                    sessionOwnerActor.emplace(owner.value, actor.get());
                }
            }
        }

        const float exitRadius =
            activeConfig.aoiExitRadius >= activeConfig.aoiEnterRadius ? activeConfig.aoiExitRadius : activeConfig.aoiEnterRadius;
        for (const ConnectionId conn : activeConns) {
            Actor *viewerActor = nullptr;
            const auto explicitIt = connectionViewerActors.find(conn);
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
                        conn, ViewerInterest{SpatialPosition{pos.x, pos.y, pos.z}, activeConfig.aoiEnterRadius, exitRadius});
                }
            }
        }
    }

    void NetworkWorldSession::PostWorldTick(double deltaSeconds, bool applyWorldOps)
    {
        if (applyWorldOps && worldHost) {
            worldHost->PostTickApply();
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
