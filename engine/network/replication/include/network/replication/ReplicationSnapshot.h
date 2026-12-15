//
// Created on 2026/09/25.
//

#pragma once

#include <network/replication/IReplicationSource.h>
#include <network/replication/ReplicationTypes.h>
#include <network/replication/SpatialInterest.h>

#include <network/ConnectionId.h>
#include <network/detail/ByteCodec.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sky::net {

    // Full (entity, type) composite key preserving all 64 bits of ReplicatedEntityId.
    struct RecordKey {
        ReplicatedEntityId entity = 0;
        ReplicationTypeId  type   = 0;

        constexpr bool operator==(const RecordKey &rhs) const
        {
            return entity == rhs.entity && type == rhs.type;
        }
    };

    struct RecordKeyHash {
        size_t operator()(const RecordKey &key) const noexcept
        {
            const uint64_t mixed = key.entity ^ (static_cast<uint64_t>(key.type) * 0x9E3779B97F4A7C15ull);
            return std::hash<uint64_t>{}(mixed ^ (mixed >> 33));
        }
    };

    // Immutable ref-counted byte buffer shared across GatherFrame, baselines, and pending snapshots (O(1) copy).
    struct NetByteBlob {
        std::shared_ptr<const std::vector<uint8_t>> data;

        static NetByteBlob FromVector(std::vector<uint8_t> &&bytes)
        {
            if (bytes.empty()) {
                return {};
            }
            return NetByteBlob{std::make_shared<const std::vector<uint8_t>>(std::move(bytes))};
        }

        bool   Empty() const noexcept { return !data || data->empty(); }
        size_t Size() const noexcept { return data ? data->size() : 0u; }

        std::span<const uint8_t> Span() const noexcept
        {
            return data ? std::span<const uint8_t>(*data) : std::span<const uint8_t>{};
        }

        void Clear() noexcept { data.reset(); }

        bool operator==(const NetByteBlob &rhs) const noexcept
        {
            if (data == rhs.data) {
                return true;
            }
            if (Empty() && rhs.Empty()) {
                return true;
            }
            if (!data || !rhs.data) {
                return false;
            }
            return *data == *rhs.data;
        }

        bool operator!=(const NetByteBlob &rhs) const noexcept { return !(*this == rhs); }
    };

    // Encoded bytes for one record, cached per server and validated by revision.
    struct EncodedRecord {
        uint32_t                 revision = 0;
        NetByteBlob              full;
        std::vector<NetByteBlob> fields;
    };

    // Per-server cache keyed by (entity,type) reusing one encode per tick; node-based storage keeps pointers stable.
    class EncodedRecordCache {
    public:
        static RecordKey MakeKey(ReplicatedEntityId entity, ReplicationTypeId type)
        {
            return RecordKey{entity, type};
        }

        EncodedRecord *Find(const RecordKey &key, uint32_t revision)
        {
            const auto it = entries.find(key);
            if (it != entries.end() && it->second.revision == revision) {
                return &it->second;
            }
            return nullptr;
        }

        EncodedRecord &Create(const RecordKey &key, uint32_t revision)
        {
            EncodedRecord &entry = entries[key];
            entry.revision = revision;
            entry.full.Clear();
            entry.fields.clear();
            return entry;
        }

        void   Erase(const RecordKey &key) { entries.erase(key); }
        void   Clear() { entries.clear(); }
        size_t Size() const { return entries.size(); }

    private:
        std::unordered_map<RecordKey, EncodedRecord, RecordKeyHash> entries;
    };

    // One record gathered once per server tick and shared across all connections.
    struct GatheredRecord {
        RecordKey                       key{};
        FieldMask                       dirty        = 0;
        uint32_t                        fieldCount   = 0;
        uint32_t                        revision     = 0;
        const NetByteBlob              *cachedFull   = nullptr;
        const std::vector<NetByteBlob> *cachedFields = nullptr;
        NetByteBlob                     ownedFull;
        std::vector<NetByteBlob>        ownedFields;

        const NetByteBlob &Full() const
        {
            return cachedFull != nullptr ? *cachedFull : ownedFull;
        }
        const std::vector<NetByteBlob> &Fields() const
        {
            return cachedFields != nullptr ? *cachedFields : ownedFields;
        }
    };

    struct TickSnapshotFrame {
        std::vector<GatheredRecord> records;

        void Clear() { records.clear(); }
    };

    // Encodes/decodes replication messages and manages the per-connection ack-driven baseline.
    class SnapshotCodec {
    public:
        struct PendingRecord {
            RecordKey                key{};
            uint32_t                 fieldCount = 0;
            FieldMask                mask       = 0;
            uint32_t                 revision   = 0;
            NetByteBlob              full;
            std::vector<NetByteBlob> fields;
        };

        struct PendingSnapshot {
            SnapshotSequence           sequence = 0;
            std::vector<PendingRecord> records;
        };

        struct ConnectionState {
            SnapshotSequence lastAck       = 0;
            SnapshotSequence lastSent      = 0;
            uint32_t         ticksSinceAck = 0;
            bool             hasBaseline   = false;
            // Latest transmitted values (avoid redundant sends during RTT) and confirmed acked baseline.
            std::unordered_map<RecordKey, NetByteBlob, RecordKeyHash>              baseline;
            std::unordered_map<RecordKey, std::vector<NetByteBlob>, RecordKeyHash> fieldBaseline;
            std::unordered_map<RecordKey, uint32_t, RecordKeyHash>                 baselineRevision;
            std::unordered_map<RecordKey, NetByteBlob, RecordKeyHash>              ackedBaseline;
            std::unordered_map<RecordKey, std::vector<NetByteBlob>, RecordKeyHash> ackedFieldBaseline;
            std::unordered_map<RecordKey, uint32_t, RecordKeyHash>                 deferredTicks;
            std::deque<PendingSnapshot>                                            pendingSnapshots;
            std::unordered_set<ReplicatedEntityId>                                 visibleEntities;
        };

        // Stage 1 (shared per tick): gather and encode all records once for reuse across connections.
        static void GatherFrame(IReplicationSource &source, TickSnapshotFrame &frame, EncodedRecordCache *cache = nullptr);

        // Stage 2 (per connection): filter, prioritize with anti-starvation, delta-encode, and split.
        static void BuildStateMessagesFromFrame(const TickSnapshotFrame &frame, IReplicationSource &source,
                                                ConnectionState &state, const ReplicationConfig &config,
                                                SnapshotSequence firstSequence, ConnectionId viewer,
                                                std::vector<std::vector<uint8_t>> &outMessages,
                                                const std::unordered_set<ReplicatedEntityId> *visibleFilter = nullptr);

        // Single-connection convenience wrappers.
        static void BuildState(IReplicationSource &source, ConnectionState &state, const ReplicationConfig &config,
                               SnapshotSequence sequence, std::vector<uint8_t> &out);

        static void BuildStateMessages(IReplicationSource &source, ConnectionState &state, const ReplicationConfig &config,
                                       SnapshotSequence firstSequence, ConnectionId viewer,
                                       std::vector<std::vector<uint8_t>> &outMessages, EncodedRecordCache *cache = nullptr);

        // Client: apply a snapshot message, creating replicas as needed.
        static bool ApplyState(IReplicationSource &source, std::span<const uint8_t> data, SnapshotSequence &sequenceOut);

        // Client: read snapshot header metadata (sequence, baseSequence, full flag) without applying.
        static bool ParseState(std::span<const uint8_t> data, SnapshotSequence &sequenceOut, bool &fullOut);
        static bool ParseState(std::span<const uint8_t> data, SnapshotSequence &sequenceOut,
                               SnapshotSequence &baseSequenceOut, bool &fullOut);

        // Server: acknowledge snapshot sequence + optional 32-bit prior bitfield; promotes acked entries
        // and rolls back explicitly dropped in-flight records so they re-emit on the next tick.
        static void Acknowledge(ConnectionState &state, SnapshotSequence sequence, uint32_t ackBitfield = 0xFFFFFFFFu);

        // Events.
        static void BuildSpawn(ReplicatedEntityId entity, ReplicationTypeId type, std::span<const uint8_t> full,
                               std::vector<uint8_t> &out);
        static void BuildDespawn(ReplicatedEntityId entity, ReplicationTypeId type, std::vector<uint8_t> &out);
        static void BuildAck(SnapshotSequence sequence, std::vector<uint8_t> &out);
        static void BuildAck(SnapshotSequence sequence, uint32_t ackBitfield, std::vector<uint8_t> &out);
        static bool ParseEvent(std::span<const uint8_t> data, ReplicationMessage &typeOut, ReplicatedEntityId &entityOut,
                               ReplicationTypeId &typeIdOut, std::span<const uint8_t> &payloadOut);
        static bool ParseAck(std::span<const uint8_t> data, SnapshotSequence &sequenceOut);
        static bool ParseAck(std::span<const uint8_t> data, SnapshotSequence &sequenceOut, uint32_t &ackBitfieldOut);

        static bool IsCompressionAvailable();
    };

} // namespace sky::net
