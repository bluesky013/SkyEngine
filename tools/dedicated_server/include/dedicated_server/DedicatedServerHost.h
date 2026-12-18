//
// Created on 2026/12/13.
//

#pragma once

#include <core/util/Uuid.h>
#include <network/ConnectionId.h>
#include <network/ITransport.h>
#include <network/NetworkAddress.h>
#include <network/NetworkSession.h>
#include <network/world/NetworkWorldSession.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace sky {
    class ThreadPool;
    class World;
} // namespace sky

namespace sky::net {

    class ActorReplicationSource;
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
    class AsioControlServer;
#endif
    class ClusterNode;
    class ControlPlaneService;
    class NetworkHost;
    class NetworkRpcHost;
    class NetworkWorldHost;
    class ReplicationHost;

    struct DedicatedServerConfig {
        using TransportFactory = std::function<TransportPtr()>;

        std::string      gameBindAddress    = "0.0.0.0:7777";
        std::string      controlBindAddress;
        std::string      clusterBindAddress;
        std::string      adminBearerToken;
        std::string      gameTransportName  = "udp";
        std::string      clusterTransportName; // empty selects "tcp" if registered, else "loopback"
        TransportConfig  gameTransportConfig;
        TransportConfig  clusterTransportConfig;
        // Optional custom transport factories; override TransportRegistry lookups when provided.
        TransportFactory gameTransportFactory;
        TransportFactory clusterTransportFactory;
        bool             requireEncryption = false;
        bool             enableCompression = false;
        uint32_t         tickRateHz        = 30;
        uint32_t         maxConnections    = 64;
        uint32_t         workerThreads     = 0;
        uint32_t         ioLaneCount       = 1;
        float            aoiCellSize       = 32.0f;
        float            aoiEnterRadius    = 0.0f;
        float            aoiExitRadius     = 0.0f;
        uint32_t         healthTimeoutMs   = 5000;
        uint32_t         drainTimeoutMs    = 10000;
        ResumeKeyRing    keyRing;
    };

    // Headless, render-free dedicated server hosting game traffic, World replication,
    // orchestrator control plane, and bidirectional cluster RPC over TransportRegistry.
    class DedicatedServerHost {
    public:
        explicit DedicatedServerHost(const DedicatedServerConfig &config = {});
        ~DedicatedServerHost();

        bool Start();
        void Step(double deltaSeconds);
        void Stop();

        bool IsRunning() const { return running; }

        // Two-phase zone handover: freezes actor, transfers state over ClusterNode, then despawns & redirects owner.
        bool HandoverActorToPeer(ConnectionId clusterPeer, const NetworkAddress &targetGameAddress,
                                 const Uuid &actorUuid, uint32_t timeoutMs = 3000);

        World                  *GetWorld() const { return world.get(); }
        NetworkHost            *GetGameHost() const { return worldSession.GetHost(); }
        ITransport             *GetGameTransport() const { return gameTransport.get(); }
        ITransport             *GetClusterTransport() const { return clusterTransport.get(); }
        ActorReplicationSource *GetReplicationSource() const { return worldSession.GetSource(); }
        ReplicationHost        *GetReplicationHost() const { return worldSession.GetReplicationHost(); }
        NetworkWorldHost       *GetWorldHost() const { return worldSession.GetWorldHost(); }
        NetworkRpcHost         *GetRpcHost() const { return worldSession.GetRpcHost(); }
        sky::ThreadPool        *GetWorkerPool() const { return workerPool.get(); }
        ControlPlaneService    *GetControlService() const { return controlService.get(); }
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
        AsioControlServer      *GetControlServer() const { return controlServer.get(); }
#endif
        NetworkHost            *GetClusterHost() const { return clusterHost.get(); }
        ClusterNode            *GetClusterNode() const { return clusterNode.get(); }
        NetworkAddress          GetGameBoundAddress() const { return worldSession.GetBoundAddress(); }
        NetworkAddress          GetClusterBoundAddress() const;

    private:
        DedicatedServerConfig                config;
        bool                                 running = false;
        std::shared_ptr<bool>                aliveToken;
        std::unique_ptr<sky::ThreadPool>     workerPool;
        std::unique_ptr<World>               world;
        TransportPtr                         gameTransport{nullptr, nullptr};
        NetworkWorldSession                  worldSession;
        std::unique_ptr<ControlPlaneService> controlService;
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
        std::unique_ptr<AsioControlServer>   controlServer;
#endif
        TransportPtr                         clusterTransport{nullptr, nullptr};
        std::unique_ptr<NetworkHost>         clusterHost;
        std::unique_ptr<ClusterNode>         clusterNode;
        std::vector<Uuid>                    inFlightHandovers;
    };

} // namespace sky::net
