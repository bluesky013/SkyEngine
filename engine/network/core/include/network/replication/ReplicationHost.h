//
// Created on 2026/09/25.
//

#pragma once

#include <network/ConnectionId.h>
#include <network/NetworkTypes.h>
#include <network/replication/IReplicationSource.h>
#include <network/replication/ReplicationSnapshot.h>
#include <network/replication/ReplicationTick.h>
#include <network/replication/SpatialInterest.h>

#include <cstdint>
#include <deque>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky {
    class ThreadPool;
} // namespace sky

namespace sky::net {

    class NetworkHost;

    // Binds replication to NetworkHost: gathers once per tick, adapts delivery to transport caps, handles acks/events.
    class ReplicationHost {
    public:
        ReplicationHost(NetworkHost &host, IReplicationSource &source, const ReplicationConfig &config = {});
        ~ReplicationHost();

        void SetServer(bool isServer) { server = isServer; }

        void SetSpatialIndex(ISpatialInterestIndex *index) { spatialIndex = index; }
        void SetViewerInterest(ConnectionId connection, const ViewerInterest &viewer) { viewers[connection] = viewer; }
        void ClearViewerInterest(ConnectionId connection) { viewers.erase(connection); }

        // Returns connected clients currently observing entity (clients without an active AoI filter excluded when index is set unless unscoped).
        std::vector<ConnectionId> GetConnectionsViewing(ReplicatedEntityId entity, bool includeUnfiltered = false) const;

        void SetWorkerPool(sky::ThreadPool *pool, uint32_t minParallelConnections = 8)
        {
            workerPool        = pool;
            parallelThreshold = minParallelConnections > 0u ? minParallelConnections : 1u;
        }

        void Update(double deltaSeconds);

        void BroadcastSpawn(ReplicatedEntityId entity, ReplicationTypeId type);
        void BroadcastDespawn(ReplicatedEntityId entity, ReplicationTypeId type);
        void ResetState();

        SnapshotSequence          LastAppliedSequence() const { return lastApplied; }
        uint32_t                  ConnectionCount() const { return static_cast<uint32_t>(connections.size()); }
        uint64_t                  TotalTicks() const { return tick.TotalTicks(); }
        std::vector<ConnectionId> GetConnections() const;

    private:
        struct DeferredSnapshot {
            ConnectionId         connection       = INVALID_CONNECTION_ID;
            uint32_t             retriesRemaining = 8;
            std::vector<uint8_t> payload;
        };

        void             HandleConnect(ConnectionId id);
        void             HandleDisconnect(ConnectionId id);
        void             HandleMessage(ConnectionId id, ChannelId channel, MessageSequence sequence,
                                       std::span<const uint8_t> payload);
        ApplyStateResult TryApplySnapshot(ConnectionId id, std::span<const uint8_t> payload);
        DeliveryMode     StateDeliveryMode() const;

        NetworkHost        &host;
        IReplicationSource &source;
        ReplicationConfig   config;
        bool                server = false;
        ReplicationTick     tick;

        SnapshotSequence           lastApplied        = 0;
        uint32_t                   ackBitfield        = 0;
        ConnectionId               clientConnection   = INVALID_CONNECTION_ID;
        ObserverToken              connectObserver    = 0;
        ObserverToken              disconnectObserver = 0;
        ISpatialInterestIndex     *spatialIndex       = nullptr;
        sky::ThreadPool           *workerPool         = nullptr;
        uint32_t                   parallelThreshold  = 8;

        std::unordered_map<ConnectionId, ViewerInterest, ConnectionIdHash>                 viewers;
        std::unordered_map<ConnectionId, SnapshotCodec::ConnectionState, ConnectionIdHash> connections;
        std::deque<DeferredSnapshot>                                                       deferredSnapshots;
        EncodedRecordCache                                                                 encodeCache;
        TickSnapshotFrame                                                                  sharedFrame;
    };

} // namespace sky::net
