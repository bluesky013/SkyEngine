//
// Created on 2026/12/14.
//

#pragma once

#include <core/util/Uuid.h>
#include <network/ConnectionId.h>
#include <network/ITransport.h>
#include <network/NetworkSession.h>
#include <network/replication/ReplicationTypes.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

namespace sky {
    class World;
} // namespace sky

namespace sky::net {

    class ActorReplicationSource;
    class NetworkHost;
    class NetworkRpcHost;
    class NetworkWorldHost;
    class ReplicationHost;
    class UniformGridInterestIndex;

    inline constexpr ReplicationTypeId BUILTIN_REPL_TYPE_TRANSFORM    = 0xFFFF0001u;
    inline constexpr ReplicationTypeId BUILTIN_REPL_TYPE_NET_IDENTITY = 0xFFFF0002u;
    inline constexpr ReplicationTypeId BUILTIN_REPL_TYPE_DYNAMIC      = 0xFFFF0003u;

    struct NetworkWorldSessionConfig {
        bool            server                        = true;
        bool            requireEncryption             = false;
        bool            enableCompression             = false;
        bool            autoSyncViewerInterest        = true;
        bool            autoRegisterBuiltinComponents = true;
        uint32_t        tickRateHz                    = 30;
        uint32_t        maxConnections                = 64;
        uint32_t        ioLaneCount                   = 1;
        float           aoiCellSize                   = 32.0f;
        float           aoiEnterRadius                = 0.0f;
        float           aoiExitRadius                 = 0.0f;
        std::string     transportName; // empty selects highest-priority registered transport, or "loopback"
        TransportConfig transportConfig;
        std::string     bindAddress;
        std::string     connectAddress;
        ResumeKeyRing   keyRing;
    };

    // Composes per-World Transport, optional SpatialIndex, NetworkHost, ReplicationHost, WorldHost, and RpcHost.
    class NetworkWorldSession {
    public:
        NetworkWorldSession();
        ~NetworkWorldSession();

        // Starts with an explicit transport or creates an independent per-session instance from TransportRegistry.
        bool Start(World &world, const NetworkWorldSessionConfig &config, ITransport *externalTransport = nullptr,
                   bool requireBoundEndpoint = false);
        void Stop();
        void OnWorldReset();

        void     PreWorldTick();
        void     PostWorldTick(double deltaSeconds, bool applyWorldOps = false);
        uint32_t PostTickApply();

        void SetConnectionViewerActor(ConnectionId id, const Uuid &actorUuid);
        void ClearConnectionViewerActor(ConnectionId id);

        NetworkAddress            GetBoundAddress() const;
        NetworkHost              *GetHost() const { return host.get(); }
        ActorReplicationSource   *GetSource() const { return source.get(); }
        ReplicationHost          *GetReplicationHost() const { return replicationHost.get(); }
        NetworkWorldHost         *GetWorldHost() const { return worldHost.get(); }
        NetworkRpcHost           *GetRpcHost() const { return rpcHost.get(); }
        UniformGridInterestIndex *GetSpatialIndex() const { return spatialIndex.get(); }

    private:
        void SyncViewerInterests();

        World                                    *boundWorld = nullptr;
        NetworkWorldSessionConfig                 activeConfig;
        std::unique_ptr<UniformGridInterestIndex> spatialIndex;
        std::unique_ptr<NetworkHost>              host;
        std::unique_ptr<ActorReplicationSource>   source;
        std::unique_ptr<ReplicationHost>          replicationHost;
        std::unique_ptr<NetworkWorldHost>         worldHost;
        std::unique_ptr<NetworkRpcHost>           rpcHost;
        ObserverToken                             disconnectObserver = 0;
        std::unordered_map<ConnectionId, Uuid, ConnectionIdHash> connectionViewerActors;
    };

} // namespace sky::net
