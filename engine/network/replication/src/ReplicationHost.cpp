//
// Created on 2026/09/25.
//

#include <network/replication/ReplicationHost.h>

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
        return result;
    }

    std::vector<ConnectionId> ReplicationHost::GetConnectionsViewing(ReplicatedEntityId entity) const
    {
        std::vector<ConnectionId> result;
        result.reserve(connections.size());
        for (const auto &entry : connections) {
            const ConnectionId id = entry.first;
            const bool hasFilter  = (spatialIndex != nullptr && viewers.find(id) != viewers.end());
            if (!hasFilter || entry.second.visibleEntities.find(entity) != entry.second.visibleEntities.end()) {
                result.push_back(id);
            }
        }
        std::sort(result.begin(), result.end(), [](const ConnectionId &a, const ConnectionId &b) {
            return a.index != b.index ? a.index < b.index : a.generation < b.generation;
        });
        return result;
    }

    void ReplicationHost::Update(double deltaSeconds)
    {
        if (!server) {
            if (!deferredSnapshots.empty()) {
                std::deque<DeferredSnapshot> retry;
                retry.swap(deferredSnapshots);
                for (auto &item : retry) {
                    if (!TryApplySnapshot(item.connection, item.payload)) {
                        if (deferredSnapshots.size() < 4u) {
                            deferredSnapshots.push_back(std::move(item));
                        }
                    }
                }
            }
            return;
        }
        const uint32_t ticks = tick.Advance(deltaSeconds);
        for (uint32_t i = 0; i < ticks; ++i) {
            if (connections.empty()) {
                continue;
            }
            // Stage 1: single shared gather + encode for all connections on this tick.
            SnapshotCodec::GatherFrame(source, sharedFrame, &encodeCache);

            auto buildForConnection = [&](ConnectionId connId, SnapshotCodec::ConnectionState &connState,
                                          const ReplicationConfig &effectiveConfig, const ViewerInterest *viewer,
                                          std::vector<std::vector<uint8_t>> &messages) {
                const std::unordered_set<ReplicatedEntityId> *visibleFilter = nullptr;
                std::unordered_set<ReplicatedEntityId>        nextVisible;
                if (spatialIndex != nullptr && viewer != nullptr) {
                    spatialIndex->Query(*viewer, connState.visibleEntities, nextVisible);
                    connState.visibleEntities = std::move(nextVisible);
                    visibleFilter             = &connState.visibleEntities;
                }
                const SnapshotSequence firstSequence = connState.lastSent + 1;
                SnapshotCodec::BuildStateMessagesFromFrame(sharedFrame, source, connState, effectiveConfig,
                                                           firstSequence, connId, messages, visibleFilter);
            };

            if (workerPool != nullptr && connections.size() >= parallelThreshold && workerPool->GetThreadCount() > 1u) {
                struct ConnWork {
                    ConnectionId                       id;
                    SnapshotCodec::ConnectionState    *state  = nullptr;
                    const ViewerInterest              *viewer = nullptr;
                    ReplicationConfig                  effectiveConfig;
                    std::vector<std::vector<uint8_t>>  messages;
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
                std::sort(work.begin(), work.end(), [](const ConnWork &a, const ConnWork &b) {
                    return a.id.index != b.id.index ? a.id.index < b.id.index : a.id.generation < b.id.generation;
                });

                const uint32_t batchCount = std::min<uint32_t>(workerPool->GetThreadCount(),
                                                               static_cast<uint32_t>(work.size()));
                auto done = workerPool->Parallel(batchCount, [&](uint32_t batchIdx, uint32_t totalBatches,
                                                                 sky::ThreadContext &) {
                    const size_t total = work.size();
                    const size_t begin = (total * batchIdx) / totalBatches;
                    const size_t end   = (total * (batchIdx + 1u)) / totalBatches;
                    for (size_t idx = begin; idx < end; ++idx) {
                        auto &item = work[idx];
                        buildForConnection(item.id, *item.state, item.effectiveConfig, item.viewer, item.messages);
                    }
                });
                done.wait();

                for (const auto &item : work) {
                    for (const auto &message : item.messages) {
                        host.Send(item.id, REPLICATION_STATE_CHANNEL, message, DeliveryMode::UnreliableSequenced);
                    }
                }
            } else {
                for (auto &entry : connections) {
                    ReplicationConfig effectiveConfig = config;
                    const uint32_t maxUserPayload = host.GetMaxUserPayload(entry.first);
                    if (maxUserPayload > 0 && effectiveConfig.maxMessageBytes > maxUserPayload) {
                        effectiveConfig.maxMessageBytes = maxUserPayload;
                    }
                    const ViewerInterest *viewer = nullptr;
                    const auto viewerIt = viewers.find(entry.first);
                    if (viewerIt != viewers.end()) {
                        viewer = &viewerIt->second;
                    }
                    std::vector<std::vector<uint8_t>> messages;
                    buildForConnection(entry.first, entry.second, effectiveConfig, viewer, messages);
                    for (const auto &message : messages) {
                        host.Send(entry.first, REPLICATION_STATE_CHANNEL, message, DeliveryMode::UnreliableSequenced);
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
        for (auto &entry : connections) {
            host.Send(entry.first, REPLICATION_EVENT_CHANNEL, message, DeliveryMode::ReliableOrdered);
        }
    }

    void ReplicationHost::BroadcastDespawn(ReplicatedEntityId entity, ReplicationTypeId type)
    {
        encodeCache.Erase(EncodedRecordCache::MakeKey(entity, type));
        std::vector<uint8_t> message;
        SnapshotCodec::BuildDespawn(entity, type, message);
        for (auto &entry : connections) {
            host.Send(entry.first, REPLICATION_EVENT_CHANNEL, message, DeliveryMode::ReliableOrdered);
        }
    }

    void ReplicationHost::HandleConnect(ConnectionId id)
    {
        if (server) {
            connections[id];
        } else {
            clientConnection = id;
        }
    }

    void ReplicationHost::HandleDisconnect(ConnectionId id)
    {
        connections.erase(id);
        viewers.erase(id);
        if (id == clientConnection) {
            clientConnection = INVALID_CONNECTION_ID;
            deferredSnapshots.clear();
        }
    }

    bool ReplicationHost::TryApplySnapshot(ConnectionId id, std::span<const uint8_t> payload)
    {
        SnapshotSequence sequence     = 0;
        SnapshotSequence baseSequence = 0;
        bool full = false;
        if (!SnapshotCodec::ParseState(payload, sequence, baseSequence, full)) {
            return true; // malformed: discard without deferring
        }
        if (!full) {
            if (sequence <= lastApplied || baseSequence > lastApplied) {
                return true; // stale or invalid base: discard without deferring
            }
        }
        SnapshotSequence applied = 0;
        if (!SnapshotCodec::ApplyState(source, payload, applied)) {
            return false; // target replica not ready yet (e.g. ActorSpawn pending PostTickApply)
        }
        if (applied > lastApplied) {
            const uint32_t delta = applied - lastApplied;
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
            host.Send(id, REPLICATION_EVENT_CHANNEL, ack, DeliveryMode::ReliableOrdered);
        }
        return true;
    }

    void ReplicationHost::HandleMessage(ConnectionId id, ChannelId channel, MessageSequence /*sequence*/,
                                        std::span<const uint8_t> payload)
    {
        if (server) {
            if (channel != REPLICATION_EVENT_CHANNEL) {
                return;
            }
            SnapshotSequence ack = 0;
            uint32_t bitfield = 0xFFFFFFFFu;
            if (SnapshotCodec::ParseAck(payload, ack, bitfield)) {
                const auto it = connections.find(id);
                if (it != connections.end()) {
                    SnapshotCodec::Acknowledge(it->second, ack, bitfield);
                }
            }
            return;
        }

        if (channel == REPLICATION_STATE_CHANNEL) {
            if (!TryApplySnapshot(id, payload)) {
                if (deferredSnapshots.size() >= 4u) {
                    deferredSnapshots.pop_front();
                }
                deferredSnapshots.push_back(
                    DeferredSnapshot{id, std::vector<uint8_t>(payload.begin(), payload.end())});
            }
        } else if (channel == REPLICATION_EVENT_CHANNEL) {
            ReplicationMessage       message = ReplicationMessage::Ack;
            ReplicatedEntityId       entity = 0;
            ReplicationTypeId        type = 0;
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
                    record->Apply(recordData);
                }
            } else if (message == ReplicationMessage::Despawn) {
                if (!source.DestroyReplica(entity, type)) {
                    LOG_E("Replication", "Replica removal rejected for entity %llu, type %u", static_cast<unsigned long long>(entity), type);
                }
            }
        }
    }

} // namespace sky::net
