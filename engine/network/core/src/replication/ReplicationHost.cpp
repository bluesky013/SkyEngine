//
// Created on 2026/09/25.
//

#include <network/replication/ReplicationHost.h>

#include <network/NetworkHost.h>
#include <core/async/ThreadPool.h>
#include <core/logger/Logger.h>

#include <algorithm>

namespace sky::net {

    ReplicationHost::ReplicationHost(NetworkHost &host, IReplicationSource &source, const ReplicationConfig &config)
        : host(host), source(source), config(config), tick(config.tickRateHz)
    {
        connectObserver = host.AddConnectObserver([this](ConnectionId id) { HandleConnect(id); });
        disconnectObserver =
            host.AddDisconnectObserver([this](ConnectionId id, DisconnectReason) { HandleDisconnect(id); });
        const auto onMessage = [this](ConnectionId id, ChannelId channel, MessageSequence sequence,
                                      std::span<const uint8_t> payload) {
            HandleMessage(id, channel, sequence, payload);
        };
        host.RegisterChannelHandler(REPLICATION_STATE_CHANNEL, onMessage);
        host.RegisterChannelHandler(REPLICATION_EVENT_CHANNEL, onMessage);
    }

    ReplicationHost::~ReplicationHost()
    {
        host.UnregisterChannelHandler(REPLICATION_STATE_CHANNEL);
        host.UnregisterChannelHandler(REPLICATION_EVENT_CHANNEL);
        host.RemoveConnectObserver(connectObserver);
        host.RemoveDisconnectObserver(disconnectObserver);
    }

    std::vector<ConnectionId> ReplicationHost::GetConnections() const
    {
        std::vector<ConnectionId> result;
        result.reserve(connections.size());
        for (const auto &entry : connections) {
            result.push_back(entry.first);
        }
        std::sort(result.begin(), result.end());
        return result;
    }

    std::vector<ConnectionId> ReplicationHost::GetConnectionsViewing(ReplicatedEntityId entity,
                                                                     bool includeUnfiltered) const
    {
        std::vector<ConnectionId> result;
        result.reserve(connections.size());
        for (const auto &entry : connections) {
            const ConnectionId id = entry.first;
            if (spatialIndex == nullptr) {
                result.push_back(id);
                continue;
            }
            const bool hasViewer = viewers.find(id) != viewers.end();
            if (!hasViewer) {
                if (includeUnfiltered) {
                    result.push_back(id);
                }
                continue;
            }
            if (entry.second.visibleEntities.find(entity) != entry.second.visibleEntities.end()) {
                result.push_back(id);
            }
        }
        std::sort(result.begin(), result.end());
        return result;
    }

    DeliveryMode ReplicationHost::StateDeliveryMode() const
    {
        for (uint8_t r = 0; r < static_cast<uint8_t>(NetworkRole::Count); ++r) {
            ITransport *transport = host.GetTransport(static_cast<NetworkRole>(r));
            if (transport != nullptr) {
                return transport->GetCaps().Supports(DeliveryMode::UnreliableSequenced)
                           ? DeliveryMode::UnreliableSequenced
                           : DeliveryMode::ReliableOrdered;
            }
        }
        return DeliveryMode::UnreliableSequenced;
    }

    void ReplicationHost::ResetState()
    {
        lastApplied = 0;
        ackBitfield = 0;
        deferredSnapshots.clear();
        encodeCache.Clear();
        sharedFrame.records.clear();
        viewers.clear();
        for (auto &entry : connections) {
            entry.second = SnapshotCodec::ConnectionState{};
        }
    }

    void ReplicationHost::Update(double deltaSeconds)
    {
        if (!server) {
            if (!deferredSnapshots.empty()) {
                std::deque<DeferredSnapshot> retry;
                retry.swap(deferredSnapshots);
                for (auto &item : retry) {
                    const ApplyStateResult res = TryApplySnapshot(item.connection, item.payload);
                    if (res == ApplyStateResult::ReplicaNotReady && item.retriesRemaining > 1u &&
                        deferredSnapshots.size() < 4u) {
                        --item.retriesRemaining;
                        deferredSnapshots.push_back(std::move(item));
                    }
                }
            }
            return;
        }

        const uint32_t ticks = tick.Advance(deltaSeconds);
        if (ticks == 0u) {
            return;
        }
        const DeliveryMode stateMode = StateDeliveryMode();

        for (uint32_t i = 0; i < ticks; ++i) {
            if (connections.empty()) {
                continue;
            }
            SnapshotCodec::GatherFrame(source, sharedFrame, &encodeCache);
            if (encodeCache.Size() > sharedFrame.records.size() * 2u + 64u) {
                std::unordered_set<RecordKey, RecordKeyHash> liveKeys;
                liveKeys.reserve(sharedFrame.records.size());
                for (const auto &rec : sharedFrame.records) {
                    liveKeys.insert(rec.key);
                }
                encodeCache.EraseIf([&](const RecordKey &k) { return liveKeys.find(k) == liveKeys.end(); });
            }

            struct ConnWork {
                ConnectionId                         id;
                SnapshotCodec::ConnectionState      *state  = nullptr;
                const ViewerInterest                *viewer = nullptr;
                ReplicationConfig                    effectiveConfig;
                std::vector<std::vector<uint8_t>>    messages;
                std::vector<RecordKey>               exitedRecords;
            };

            std::vector<ConnWork> work;
            work.reserve(connections.size());
            for (auto &entry : connections) {
                ConnWork item;
                item.id              = entry.first;
                item.state           = &entry.second;
                item.effectiveConfig = config;
                const uint32_t maxUserPayload = host.GetMaxUserPayload(entry.first);
                if (maxUserPayload > 0 && item.effectiveConfig.maxMessageBytes > maxUserPayload) {
                    item.effectiveConfig.maxMessageBytes = maxUserPayload;
                }
                const auto viewerIt = viewers.find(entry.first);
                if (viewerIt != viewers.end()) {
                    item.viewer = &viewerIt->second;
                }
                work.push_back(std::move(item));
            }
            std::sort(work.begin(), work.end(), [](const ConnWork &a, const ConnWork &b) { return a.id < b.id; });

            auto buildItem = [&](ConnWork &item) {
                const std::unordered_set<ReplicatedEntityId> *visibleFilter = nullptr;
                if (spatialIndex != nullptr && item.viewer != nullptr) {
                    std::unordered_set<ReplicatedEntityId> nextVisible;
                    spatialIndex->Query(*item.viewer, item.state->visibleEntities, nextVisible);

                    // Collect entities that exited AoI so we emit Despawn and free per-connection baselines.
                    for (const ReplicatedEntityId prevEnt : item.state->visibleEntities) {
                        if (nextVisible.find(prevEnt) == nextVisible.end()) {
                            for (const auto &rec : item.state->baseline) {
                                if (rec.first.entity == prevEnt) {
                                    item.exitedRecords.push_back(rec.first);
                                }
                            }
                            for (const auto &rec : item.state->fieldBaseline) {
                                if (rec.first.entity == prevEnt) {
                                    item.exitedRecords.push_back(rec.first);
                                }
                            }
                            SnapshotCodec::ForgetEntity(*item.state, prevEnt);
                        }
                    }
                    item.state->visibleEntities = std::move(nextVisible);
                    visibleFilter               = &item.state->visibleEntities;
                }
                SnapshotSequence firstSequence = item.state->lastSent + 1u;
                if (firstSequence == 0u) {
                    firstSequence = 1u;
                }
                SnapshotCodec::BuildStateMessagesFromFrame(sharedFrame, source, *item.state, item.effectiveConfig,
                                                           firstSequence, item.id, item.messages, visibleFilter);
            };

            if (workerPool != nullptr && work.size() >= parallelThreshold && workerPool->GetThreadCount() > 1u) {
                const uint32_t batchCount =
                    std::min<uint32_t>(workerPool->GetThreadCount(), static_cast<uint32_t>(work.size()));
                auto done = workerPool->Parallel(batchCount, [&](uint32_t batchIdx, uint32_t totalBatches,
                                                                 sky::ThreadContext &) {
                    const size_t total = work.size();
                    const size_t begin = (total * batchIdx) / totalBatches;
                    const size_t end   = (total * (batchIdx + 1u)) / totalBatches;
                    for (size_t idx = begin; idx < end; ++idx) {
                        buildItem(work[idx]);
                    }
                });
                done.wait();
            } else {
                for (auto &item : work) {
                    buildItem(item);
                }
            }

            std::vector<uint8_t> despawnBuf;
            for (auto &item : work) {
                for (const RecordKey &exited : item.exitedRecords) {
                    SnapshotCodec::BuildDespawn(exited.entity, exited.type, despawnBuf);
                    (void)host.Send(item.id, REPLICATION_EVENT_CHANNEL, despawnBuf, DeliveryMode::ReliableOrdered);
                }
                for (const auto &message : item.messages) {
                    const NetResult res = host.Send(item.id, REPLICATION_STATE_CHANNEL, message, stateMode);
                    if (res != NetResult::Ok) {
                        SnapshotSequence seq = 0;
                        bool             full = false;
                        if (SnapshotCodec::ParseState(message, seq, full)) {
                            SnapshotCodec::RollbackPendingSequence(*item.state, seq);
                        }
                    }
                }
            }
        }
    }

    void ReplicationHost::BroadcastSpawn(ReplicatedEntityId entity, ReplicationTypeId type)
    {
        IReplicationRecord *record = source.FindReplica(entity, type);
        if (record == nullptr) {
            return;
        }
        std::vector<uint8_t> full;
        record->Encode(full);
        std::vector<uint8_t> message;
        SnapshotCodec::BuildSpawn(entity, type, full, message);
        if (message.empty()) {
            return;
        }
        const RecordKey   key  = EncodedRecordCache::MakeKey(entity, type);
        const NetByteBlob blob = NetByteBlob::FromVector(std::move(full));
        for (auto &entry : connections) {
            if (spatialIndex != nullptr) {
                const auto vit = viewers.find(entry.first);
                if (vit != viewers.end() &&
                    entry.second.visibleEntities.find(entity) == entry.second.visibleEntities.end()) {
                    continue;
                }
            }
            if (!source.IsRelevantFor(*record, entry.first)) {
                continue;
            }
            if (host.Send(entry.first, REPLICATION_EVENT_CHANNEL, message, DeliveryMode::ReliableOrdered) ==
                NetResult::Ok) {
                if (record->FieldCount() == 0) {
                    entry.second.baseline[key]      = blob;
                    entry.second.ackedBaseline[key] = blob;
                    if (record->Revision() != 0) {
                        entry.second.baselineRevision[key] = record->Revision();
                    }
                }
            }
        }
    }

    void ReplicationHost::BroadcastDespawn(ReplicatedEntityId entity, ReplicationTypeId type)
    {
        const RecordKey key = EncodedRecordCache::MakeKey(entity, type);
        encodeCache.Erase(key);
        std::vector<uint8_t> message;
        SnapshotCodec::BuildDespawn(entity, type, message);
        for (auto &entry : connections) {
            SnapshotCodec::ForgetRecord(entry.second, key);
            (void)host.Send(entry.first, REPLICATION_EVENT_CHANNEL, message, DeliveryMode::ReliableOrdered);
        }
    }

    void ReplicationHost::HandleConnect(ConnectionId id)
    {
        if (server) {
            connections[id];
        } else {
            clientConnection = id;
            lastApplied      = 0;
            ackBitfield      = 0;
            deferredSnapshots.clear();
        }
    }

    void ReplicationHost::HandleDisconnect(ConnectionId id)
    {
        connections.erase(id);
        viewers.erase(id);
        if (id == clientConnection) {
            clientConnection = INVALID_CONNECTION_ID;
            lastApplied      = 0;
            ackBitfield      = 0;
            deferredSnapshots.clear();
        }
    }

    ApplyStateResult ReplicationHost::TryApplySnapshot(ConnectionId id, std::span<const uint8_t> payload)
    {
        SnapshotSequence sequence     = 0;
        SnapshotSequence baseSequence = 0;
        bool             full         = false;
        if (!SnapshotCodec::ParseState(payload, sequence, baseSequence, full) || sequence == 0) {
            return ApplyStateResult::Malformed;
        }
        // Reject stale or replayed snapshots even when marked full so old state cannot clobber newer state.
        if (lastApplied != 0 && !SeqGreater(sequence, lastApplied)) {
            return ApplyStateResult::Ok;
        }
        if (!full && baseSequence != 0 && (lastApplied == 0 || SeqGreater(baseSequence, lastApplied))) {
            return ApplyStateResult::Ok;
        }

        SnapshotSequence       applied = 0;
        const ApplyStateResult result  = SnapshotCodec::ApplyStateEx(source, payload, applied);
        if (result != ApplyStateResult::Ok) {
            return result;
        }

        if (lastApplied == 0 || SeqGreater(applied, lastApplied)) {
            const uint32_t delta = lastApplied == 0 ? 0u : (applied - lastApplied);
            if (lastApplied == 0 || delta > 32u) {
                ackBitfield = 0;
            } else if (delta == 32u) {
                ackBitfield = (1u << 31u);
            } else {
                ackBitfield = (ackBitfield << delta) | (1u << (delta - 1u));
            }
            lastApplied = applied;
        }
        std::vector<uint8_t> ack;
        SnapshotCodec::BuildAck(lastApplied, ackBitfield, ack);
        if (IsValid(id)) {
            (void)host.Send(id, REPLICATION_EVENT_CHANNEL, ack, DeliveryMode::ReliableOrdered);
        }
        return ApplyStateResult::Ok;
    }

    void ReplicationHost::HandleMessage(ConnectionId id, ChannelId channel, MessageSequence /*sequence*/,
                                        std::span<const uint8_t> payload)
    {
        if (server) {
            if (channel != REPLICATION_EVENT_CHANNEL) {
                return;
            }
            SnapshotSequence ack      = 0;
            uint32_t         bitfield = 0xFFFFFFFFu;
            if (SnapshotCodec::ParseAck(payload, ack, bitfield)) {
                const auto it = connections.find(id);
                if (it != connections.end()) {
                    SnapshotCodec::Acknowledge(it->second, ack, bitfield);
                }
            }
            return;
        }

        if (channel == REPLICATION_STATE_CHANNEL) {
            const ApplyStateResult res = TryApplySnapshot(id, payload);
            if (res == ApplyStateResult::ReplicaNotReady) {
                if (deferredSnapshots.size() >= 4u) {
                    deferredSnapshots.pop_front();
                }
                deferredSnapshots.push_back(
                    DeferredSnapshot{id, 8u, std::vector<uint8_t>(payload.begin(), payload.end())});
            }
        } else if (channel == REPLICATION_EVENT_CHANNEL) {
            ReplicationMessage       message = ReplicationMessage::Ack;
            ReplicatedEntityId       entity  = 0;
            ReplicationTypeId        type    = 0;
            std::span<const uint8_t> recordData;
            if (!SnapshotCodec::ParseEvent(payload, message, entity, type, recordData)) {
                return;
            }
            if (message == ReplicationMessage::Spawn) {
                IReplicationRecord *record = source.FindReplica(entity, type);
                if (record == nullptr) {
                    record = source.CreateReplica(entity, type);
                }
                if (record != nullptr) {
                    (void)record->TryApply(recordData);
                }
            } else if (message == ReplicationMessage::Despawn) {
                if (!source.DestroyReplica(entity, type)) {
                    LOG_E("Replication", "Replica removal rejected for entity %llu, type %u",
                          static_cast<unsigned long long>(entity), type);
                }
            }
        }
    }

} // namespace sky::net
