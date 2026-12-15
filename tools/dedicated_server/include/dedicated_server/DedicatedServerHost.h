//
// Created on 2026/12/13.
//

#pragma once

#include <core/util/Uuid.h>
#include <network/ConnectionId.h>
#include <network/NetworkAddress.h>
#include <network/NetworkSession.h>
#include <network/asio/AsioTlsConfig.h>
#include <network/asio/AsioWebSocketBackend.h>
#include <network/world/NetworkWorldSession.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace sky {
    class ThreadPool;
    class World;
} // namespace sky

namespace sky::net {

    class ActorReplicationSource;
    class AsioControlServer;
    class AsioTcpTlsBackend;
    class ClusterNode;
    class ControlPlaneService;
    class INetBackend;
    class INetListener;
    class NetworkHost;
    class NetworkRpcHost;
    class NetworkWorldHost;
    class ReplicationHost;
    class UniformGridInterestIndex;

    enum class DedicatedGameBackend : uint8_t {
        Enet = 0,
        Gns,
        WebSocket,
        Count
    };

    struct DedicatedServerConfig {
        using BackendFactory = std::function<std::unique_ptr<INetBackend>()>;

        std::string          gameBindAddress    = "0.0.0.0:7777";
        std::string          controlBindAddress = "127.0.0.1:8080";
        std::string          clusterBindAddress;
        std::string          adminBearerToken;
        DedicatedGameBackend gameBackend        = DedicatedGameBackend::Enet;
        // Optional custom transport factory; overrides gameBackend when provided.
        BackendFactory       gameBackendFactory;
        bool                 requireEncryption  = false;
        bool                 enableCompression  = false;
        uint32_t             tickRateHz         = 30;
        uint32_t             maxConnections     = 64;
        uint32_t             workerThreads      = 0;
        uint32_t             ioLaneCount        = 1;
        float                aoiCellSize        = 32.0f;
        float                aoiEnterRadius     = 0.0f;
        float                aoiExitRadius      = 0.0f;
        uint32_t             healthTimeoutMs    = 5000;
        uint32_t             drainTimeoutMs     = 10000;
        ResumeKeyRing        keyRing;
        AsioTlsConfig        clusterTls;
        AsioWebSocketConfig  wsConfig;
    };

    // Headless, render-free dedicated server hosting game traffic, World replication,
    // Asio HTTP control probes, and optional Asio mTLS cluster RPC.
    class DedicatedServerHost {
    public:
        explicit DedicatedServerHost(const DedicatedServerConfig &config = {});
        ~DedicatedServerHost();

        bool Start();
        void Step(double deltaSeconds);
        void Stop();

        bool IsRunning() const { return running; }

        // Seamless zone handover: transfers actor state over ClusterNode, then despawns locally and redirects owner.
        bool HandoverActorToPeer(ConnectionId clusterPeer, const NetworkAddress &targetGameAddress,
                                 const Uuid &actorUuid, uint32_t timeoutMs = 3000);

        World                    *GetWorld() const { return world.get(); }
        NetworkHost              *GetGameHost() const { return worldSession.GetHost(); }
        INetBackend              *GetGameBackend() const { return gameTransport.get(); }
        ActorReplicationSource   *GetReplicationSource() const { return worldSession.GetSource(); }
        ReplicationHost          *GetReplicationHost() const { return worldSession.GetReplicationHost(); }
        NetworkWorldHost         *GetWorldHost() const { return worldSession.GetWorldHost(); }
        NetworkRpcHost           *GetRpcHost() const { return worldSession.GetRpcHost(); }
        sky::ThreadPool          *GetWorkerPool() const { return workerPool.get(); }
        ControlPlaneService      *GetControlService() const { return controlService.get(); }
        AsioControlServer        *GetControlServer() const { return controlServer.get(); }
        NetworkHost              *GetClusterHost() const { return clusterHost.get(); }
        ClusterNode              *GetClusterNode() const { return clusterNode.get(); }

    private:
        DedicatedServerConfig                config;
        bool                                 running = false;
        std::shared_ptr<bool>                aliveToken;
        std::unique_ptr<sky::ThreadPool>     workerPool;
        std::unique_ptr<World>               world;
        std::unique_ptr<INetBackend>         gameTransport;
        NetworkWorldSession                  worldSession;
        std::unique_ptr<ControlPlaneService> controlService;
        std::unique_ptr<AsioControlServer>   controlServer;
        std::unique_ptr<AsioTcpTlsBackend>   clusterBackend;
        std::unique_ptr<NetworkHost>         clusterHost;
        INetListener                        *clusterListener = nullptr;
        std::unique_ptr<ClusterNode>         clusterNode;
    };

} // namespace sky::net
