//
// Created on 2026/12/13.
//

#pragma once

#include <network/NetworkSession.h>
#include <network/asio/AsioTlsConfig.h>
#include <network/world/NetworkWorldSession.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace sky {
    class World;
} // namespace sky

namespace sky::net {

    class ActorReplicationSource;
    class AsioControlServer;
    class AsioTcpTlsBackend;
    class ClusterNode;
    class ControlPlaneService;
    class INetBackend;
    class NetworkHost;
    class NetworkWorldHost;
    class ReplicationHost;
    class UniformGridInterestIndex;

    enum class DedicatedGameBackend : uint8_t {
        Enet = 0,
        Gns,
        Count
    };

    struct DedicatedServerConfig {
        using BackendFactory = std::function<std::unique_ptr<INetBackend>()>;

        std::string          gameBindAddress    = "0.0.0.0:7777";
        std::string          controlBindAddress = "127.0.0.1:8080";
        std::string          adminBearerToken;
        DedicatedGameBackend gameBackend        = DedicatedGameBackend::Enet;
        // Optional custom transport factory; overrides gameBackend when provided.
        BackendFactory       gameBackendFactory;
        bool                 requireEncryption  = false;
        uint32_t             tickRateHz         = 30;
        uint32_t             maxConnections     = 64;
        float                aoiCellSize        = 32.0f;
        uint32_t             healthTimeoutMs    = 5000;
        uint32_t             drainTimeoutMs     = 10000;
        ResumeKeyRing        keyRing;
        AsioTlsConfig        clusterTls;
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

        World                    *GetWorld() const { return world.get(); }
        NetworkHost              *GetGameHost() const { return worldSession.GetHost(); }
        INetBackend              *GetGameBackend() const { return gameTransport.get(); }
        ActorReplicationSource   *GetReplicationSource() const { return worldSession.GetSource(); }
        ReplicationHost          *GetReplicationHost() const { return worldSession.GetReplicationHost(); }
        NetworkWorldHost         *GetWorldHost() const { return worldSession.GetWorldHost(); }
        ControlPlaneService      *GetControlService() const { return controlService.get(); }
        AsioControlServer        *GetControlServer() const { return controlServer.get(); }
        NetworkHost              *GetClusterHost() const { return clusterHost.get(); }
        ClusterNode              *GetClusterNode() const { return clusterNode.get(); }

    private:
        DedicatedServerConfig               config;
        bool                                running = false;
        std::unique_ptr<World>              world;
        std::unique_ptr<INetBackend>        gameTransport;
        NetworkWorldSession                 worldSession;
        std::unique_ptr<ControlPlaneService> controlService;
        std::unique_ptr<AsioControlServer>  controlServer;
        std::unique_ptr<AsioTcpTlsBackend>  clusterBackend;
        std::unique_ptr<NetworkHost>        clusterHost;
        std::unique_ptr<ClusterNode>        clusterNode;
    };

} // namespace sky::net
