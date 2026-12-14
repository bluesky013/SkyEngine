//
// Created on 2026/12/14.
//

#pragma once

#include <core/util/Uuid.h>
#include <network/ConnectionId.h>
#include <network/NetworkSession.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

namespace sky {
    class World;
} // namespace sky

namespace sky::net {

    class ActorReplicationSource;
    class INetBackend;
    class INetListener;
    class NetworkHost;
    class NetworkRpcHost;
    class NetworkWorldHost;
    class ReplicationHost;
    class UniformGridInterestIndex;

    struct NetworkWorldSessionConfig {
        bool          server                 = true;
        bool          requireEncryption      = false;
        bool          enableCompression      = false;
        bool          autoSyncViewerInterest = true;
        uint32_t      tickRateHz             = 30;
        uint32_t      maxConnections         = 64;
        uint32_t      ioLaneCount            = 1;
        float         aoiCellSize            = 32.0f;
        float         aoiEnterRadius         = 0.0f;
        float         aoiExitRadius          = 0.0f;
        std::string   bindAddress;
        std::string   connectAddress;
        ResumeKeyRing keyRing;
    };

    // Composes SpatialIndex, NetworkHost, ActorReplicationSource, ReplicationHost, and NetworkWorldHost.
    class NetworkWorldSession {
    public:
        NetworkWorldSession();
        ~NetworkWorldSession();

        // Attaches to world with an explicit backend or falls back to NetworkBackendRegistry when backend is null.
        bool Start(World &world, const NetworkWorldSessionConfig &config, INetBackend *backend = nullptr,
                   bool requireBoundEndpoint = false);
        void Stop();

        void     PreWorldTick();
        void     PostWorldTick(double deltaSeconds, bool applyWorldOps = false);
        uint32_t PostTickApply();

        // Associates a connection with a focal Actor UUID for automatic AoI viewer interest updates.
        void SetConnectionViewerActor(ConnectionId id, const Uuid &actorUuid);
        void ClearConnectionViewerActor(ConnectionId id);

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
        INetListener                             *listener = nullptr;
        std::unique_ptr<ActorReplicationSource>   source;
        std::unique_ptr<ReplicationHost>          replicationHost;
        std::unique_ptr<NetworkWorldHost>         worldHost;
        std::unique_ptr<NetworkRpcHost>           rpcHost;
        std::unordered_map<ConnectionId, Uuid, ConnectionIdHash> connectionViewerActors;
    };

} // namespace sky::net
