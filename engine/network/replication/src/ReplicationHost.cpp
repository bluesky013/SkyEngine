//
// Created on 2026/09/25.
//

#include <network/replication/ReplicationHost.h>

#include <core/logger/Logger.h>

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

            for (auto &entry : connections) {
                ReplicationConfig effectiveConfig = config;
                const uint32_t maxUserPayload = host.GetMaxUserPayload(entry.first);
                if (maxUserPayload > 0 && effectiveConfig.maxMessageBytes > maxUserPayload) {
                    effectiveConfig.maxMessageBytes = maxUserPayload;
                }

                const std::unordered_set<ReplicatedEntityId> *visibleFilter = nullptr;
                std::unordered_set<ReplicatedEntityId>        nextVisible;
                if (spatialIndex != nullptr) {
                    const auto viewerIt = viewers.find(entry.first);
                    if (viewerIt != viewers.end()) {
                        spatialIndex->Query(viewerIt->second, entry.second.visibleEntities, nextVisible);
                        entry.second.visibleEntities = nextVisible;
                        visibleFilter = &entry.second.visibleEntities;
                    }
                }

                std::vector<std::vector<uint8_t>> messages;
                const SnapshotSequence firstSequence = entry.second.lastSent + 1;
                SnapshotCodec::BuildStateMessagesFromFrame(sharedFrame, source, entry.second, effectiveConfig,
                                                           firstSequence, entry.first, messages, visibleFilter);
                for (const auto &message : messages) {
                    host.Send(entry.first, REPLICATION_STATE_CHANNEL, message, DeliveryMode::UnreliableSequenced);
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
