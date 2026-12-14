//
// Created on 2026/09/25.
//

#pragma once

#include <network/replication/IReplicationSource.h>
#include <network/replication/ReplicationSnapshot.h>
#include <network/replication/ReplicationTick.h>
#include <network/replication/SpatialInterest.h>

#include <network/ConnectionId.h>
#include <network/NetworkHost.h>

#include <cstdint>
#include <deque>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky {
    class ThreadPool;
} // namespace sky

namespace sky::net {

    // Binds replication to NetworkHost: gathers once per tick, sends per-connection snapshots, and handles acks/events.
    class ReplicationHost {
    public:
        ReplicationHost(NetworkHost &host, IReplicationSource &source, const ReplicationConfig &config = {});
        ~ReplicationHost();

        void SetServer(bool isServer) { server = isServer; }

        // Optional spatial interest index and per-connection viewer bounds (with enter/exit hysteresis).
        void SetSpatialIndex(ISpatialInterestIndex *index) { spatialIndex = index; }
        void SetViewerInterest(ConnectionId connection, const ViewerInterest &viewer) { viewers[connection] = viewer; }
        void ClearViewerInterest(ConnectionId connection) { viewers.erase(connection); }

        // Returns connected clients currently observing `entity` (all clients without an active AoI filter included).
        std::vector<ConnectionId> GetConnectionsViewing(ReplicatedEntityId entity) const;

        // Optional Core ThreadPool to parallelize Stage 2 per-connection snapshot building.
        void SetWorkerPool(sky::ThreadPool *pool, uint32_t minParallelConnections = 8)
        {
            workerPool            = pool;
            parallelThreshold     = minParallelConnections > 0u ? minParallelConnections : 1u;
        }

        void Update(double deltaSeconds);

        // Server: broadcast a spawn/despawn event on the reliable event channel.
        void BroadcastSpawn(ReplicatedEntityId entity, ReplicationTypeId type);
        void BroadcastDespawn(ReplicatedEntityId entity, ReplicationTypeId type);

        SnapshotSequence LastAppliedSequence() const { return lastApplied; }
        uint32_t         AckBitfield() const { return ackBitfield; }
        uint32_t         ConnectionCount() const { return static_cast<uint32_t>(connections.size()); }
        uint64_t         TotalTicks() const { return tick.TotalTicks(); }
        std::vector<ConnectionId> GetConnections() const;

    private:
        struct DeferredSnapshot {
            ConnectionId         connection = INVALID_CONNECTION_ID;
            std::vector<uint8_t> payload;
        };

        void HandleConnect(ConnectionId id);
        void HandleDisconnect(ConnectionId id);
        void HandleMessage(ConnectionId id, ChannelId channel, MessageSequence sequence, std::span<const uint8_t> payload);
        bool TryApplySnapshot(ConnectionId id, std::span<const uint8_t> payload);

        NetworkHost        &host;
        IReplicationSource &source;
        ReplicationConfig   config;
        bool                server = false;
        ReplicationTick     tick;

        SnapshotSequence           lastApplied        = 0;
        uint32_t                   ackBitfield        = 0;
        ConnectionId               clientConnection   = INVALID_CONNECTION_ID;
        NetworkHost::ObserverToken connectObserver    = 0;
        NetworkHost::ObserverToken disconnectObserver = 0;
        ISpatialInterestIndex     *spatialIndex       = nullptr;
        sky::ThreadPool           *workerPool         = nullptr;
        uint32_t                   parallelThreshold  = 8;
        std::unordered_map<ConnectionId, ViewerInterest, ConnectionIdHash> viewers;
        std::unordered_map<ConnectionId, SnapshotCodec::ConnectionState, ConnectionIdHash> connections;
        std::deque<DeferredSnapshot> deferredSnapshots;
        EncodedRecordCache           encodeCache;
        TickSnapshotFrame            sharedFrame;
    };

} // namespace sky::net
