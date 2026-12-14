//
// Created on 2026/12/14.
//

#include <network/world/NetworkWorldSession.h>

#include <framework/world/World.h>
#include <network/NetworkBackendRegistry.h>
#include <network/NetworkHost.h>
#include <network/replication/ReplicationHost.h>
#include <network/replication/SpatialInterest.h>
#include <network/world/ActorReplicationSource.h>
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
        spatialIndex = std::make_unique<UniformGridInterestIndex>(config.aoiCellSize);

        NetworkHostConfig hostConfig;
        hostConfig.role              = config.server ? NetworkRole::Server : NetworkRole::Client;
        hostConfig.requireEncryption = config.requireEncryption;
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
        replConfig.tickRateHz = config.tickRateHz > 0u ? config.tickRateHz : 30u;
        replicationHost = std::make_unique<ReplicationHost>(*host, *source, replConfig);
        replicationHost->SetServer(config.server);
        replicationHost->SetSpatialIndex(spatialIndex.get());

        worldHost = std::make_unique<NetworkWorldHost>(*host, world);
        worldHost->SetServer(config.server);
        return true;
    }

    void NetworkWorldSession::Stop()
    {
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
    }

    void NetworkWorldSession::PreWorldTick()
    {
        if (host) {
            host->Update();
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
        if (replicationHost) {
            replicationHost->Update(deltaSeconds);
        }
    }

    uint32_t NetworkWorldSession::PostTickApply()
    {
        return worldHost ? worldHost->PostTickApply() : 0u;
    }

} // namespace sky::net
