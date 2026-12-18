//
// Created on 2026/09/25.
//

#include <network/replication/ReplicationSnapshot.h>

#include <network/NetworkTypes.h>
#include <network/detail/ByteCodec.h>
#include <network/replication/IReplicationSource.h>

#if defined(SKY_NETWORK_LZ4)
#include <lz4.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

namespace sky::net {

    namespace {

        constexpr uint8_t  SNAPSHOT_FLAG_FULL              = 0x01u;
        constexpr uint8_t  SNAPSHOT_FLAG_COMPRESSED        = 0x02u;
        constexpr uint8_t  SNAPSHOT_VALID_FLAGS            = SNAPSHOT_FLAG_FULL | SNAPSHOT_FLAG_COMPRESSED;
        constexpr uint32_t MAX_SNAPSHOT_UNCOMPRESSED_BYTES = 1u * 1024u * 1024u;
        constexpr uint32_t SNAPSHOT_HEADER_SIZE            = 12;
        constexpr size_t   MAX_WIRE_BLOB_SIZE              = 0xFFFFu;

        void TryCompressSnapshotBody(std::vector<uint8_t> &msg, size_t headerSize, uint32_t thresholdBytes)
        {
#if defined(SKY_NETWORK_LZ4)
            if (msg.size() <= headerSize) {
                return;
            }
            const size_t rawSize = msg.size() - headerSize;
            if (rawSize < thresholdBytes || rawSize > MAX_SNAPSHOT_UNCOMPRESSED_BYTES) {
                return;
            }
            const int maxDst = LZ4_compressBound(static_cast<int>(rawSize));
            if (maxDst <= 0) {
                return;
            }
            std::vector<uint8_t> compressed(static_cast<size_t>(maxDst));
            const int written = LZ4_compress_default(
                reinterpret_cast<const char *>(msg.data() + headerSize),
                reinterpret_cast<char *>(compressed.data()), static_cast<int>(rawSize), maxDst);
            if (written <= 0 || static_cast<size_t>(written) + 4u >= rawSize) {
                return;
            }
            msg[1] |= SNAPSHOT_FLAG_COMPRESSED;
            msg.resize(headerSize);
            ByteWriter writer(msg);
            writer.U32(static_cast<uint32_t>(rawSize));
            writer.Bytes(std::span<const uint8_t>(compressed.data(), static_cast<size_t>(written)));
#else
            (void)msg;
            (void)headerSize;
            (void)thresholdBytes;
#endif
        }

        class GatheredRecordView final : public IReplicationRecord {
        public:
            explicit GatheredRecordView(const GatheredRecord &record) : rec(record) {}

            ReplicatedEntityId Entity() const override { return rec.key.entity; }
            ReplicationTypeId  Type() const override { return rec.key.type; }

            void Encode(std::vector<uint8_t> &out) const override
            {
                const auto span = rec.Full().Span();
                out.assign(span.begin(), span.end());
            }

            void EncodeField(uint32_t index, std::vector<uint8_t> &out) const override
            {
                const auto &fields = rec.Fields();
                if (index < fields.size()) {
                    const auto span = fields[index].Span();
                    out.assign(span.begin(), span.end());
                }
            }

            FieldMask DirtyMask() const override { return rec.dirty; }
            uint32_t  Revision() const override { return rec.revision; }
            void      Apply(std::span<const uint8_t>) override {}
            uint32_t  FieldCount() const override { return rec.fieldCount; }

        private:
            const GatheredRecord &rec;
        };

        void EncodeRecordInto(IReplicationRecord &record, const RecordKey &key, GatheredRecord &out,
                              EncodedRecordCache *cache)
        {
            out.key              = key;
            out.dirty            = record.DirtyMask();
            out.fieldCount       = record.FieldCount();
            out.revision         = record.Revision();
            const bool trackable = out.revision != 0;

            if (cache != nullptr && trackable) {
                EncodedRecord *cached = cache->Find(key, out.revision);
                if (cached == nullptr) {
                    cached = &cache->Create(key, out.revision);
                    if (out.fieldCount > 0) {
                        cached->fields.resize(out.fieldCount);
                        std::vector<uint8_t> tmp;
                        for (uint32_t f = 0; f < out.fieldCount; ++f) {
                            tmp.clear();
                            record.EncodeField(f, tmp);
                            cached->fields[f] = NetByteBlob::FromVector(std::move(tmp));
                        }
                    } else {
                        std::vector<uint8_t> tmp;
                        record.Encode(tmp);
                        cached->full = NetByteBlob::FromVector(std::move(tmp));
                    }
                }
                out.cachedFull   = &cached->full;
                out.cachedFields = &cached->fields;
            } else if (out.fieldCount > 0) {
                out.ownedFields.resize(out.fieldCount);
                std::vector<uint8_t> tmp;
                for (uint32_t f = 0; f < out.fieldCount; ++f) {
                    tmp.clear();
                    record.EncodeField(f, tmp);
                    out.ownedFields[f] = NetByteBlob::FromVector(std::move(tmp));
                }
            } else {
                std::vector<uint8_t> tmp;
                record.Encode(tmp);
                out.ownedFull = NetByteBlob::FromVector(std::move(tmp));
            }
        }

        void RollbackPendingRecords(SnapshotCodec::ConnectionState &state, const SnapshotCodec::PendingSnapshot &lost)
        {
            for (const auto &rec : lost.records) {
                if (rec.fieldCount > 0 && rec.fieldCount <= MAX_FIELD_COUNT) {
                    auto &sent = state.fieldBaseline[rec.key];
                    if (sent.size() != rec.fieldCount) {
                        sent.assign(rec.fieldCount, {});
                    }
                    const auto ackIt = state.ackedFieldBaseline.find(rec.key);
                    for (uint32_t f = 0; f < rec.fieldCount; ++f) {
                        if (!((rec.mask >> f) & 1u)) {
                            continue;
                        }
                        if (ackIt != state.ackedFieldBaseline.end() && f < ackIt->second.size()) {
                            sent[f] = ackIt->second[f];
                        } else {
                            sent[f].Clear();
                        }
                    }
                } else {
                    const auto ackIt = state.ackedBaseline.find(rec.key);
                    if (ackIt != state.ackedBaseline.end()) {
                        state.baseline[rec.key] = ackIt->second;
                    } else {
                        state.baseline.erase(rec.key);
                    }
                }
                state.baselineRevision.erase(rec.key);
            }
        }

    } // namespace

    void SnapshotCodec::GatherFrame(IReplicationSource &source, TickSnapshotFrame &frame, EncodedRecordCache *cache)
    {
        frame.Clear();
        source.ForEachRecord([&](IReplicationRecord &record) {
            const RecordKey key = EncodedRecordCache::MakeKey(record.Entity(), record.Type());
            GatheredRecord  gathered;
            EncodeRecordInto(record, key, gathered, cache);
            frame.records.push_back(std::move(gathered));
        });
    }

    void SnapshotCodec::BuildStateMessagesFromFrame(const TickSnapshotFrame &frame, IReplicationSource &source,
                                                    ConnectionState &state, const ReplicationConfig &config,
                                                    SnapshotSequence firstSequence, ConnectionId viewer,
                                                    std::vector<std::vector<uint8_t>> &outMessages,
                                                    const std::unordered_set<ReplicatedEntityId> *visibleFilter)
    {
        struct Candidate {
            const GatheredRecord *record            = nullptr;
            float                 effectivePriority = 0.0f;
            FieldMask             allowedFields     = ~static_cast<FieldMask>(0);
        };

        const bool             repair       = !state.hasBaseline || state.ticksSinceAck > config.baselineRepairTicks;
        const SnapshotSequence baseSequence = repair ? 0u : state.lastAck;

        std::vector<Candidate> candidates;
        candidates.reserve(frame.records.size());
        for (const auto &gathered : frame.records) {
            if (visibleFilter != nullptr && visibleFilter->find(gathered.key.entity) == visibleFilter->end()) {
                continue;
            }
            const GatheredRecordView view(gathered);
            if (!source.IsRelevantFor(view, viewer)) {
                continue;
            }
            const bool isInitialSync =
                repair || (gathered.fieldCount > 0 ? state.fieldBaseline.find(gathered.key) == state.fieldBaseline.end()
                                                   : state.baseline.find(gathered.key) == state.baseline.end());
            const FieldMask allowed = source.AllowedFieldsFor(view, viewer, isInitialSync);
            if (gathered.fieldCount > 0 && allowed == 0) {
                continue;
            }
            if (!repair && gathered.revision != 0) {
                const auto revIt = state.baselineRevision.find(gathered.key);
                if (revIt != state.baselineRevision.end() && revIt->second == gathered.revision) {
                    continue;
                }
            }
            const float    rawPrio  = source.PriorityFor(view, viewer);
            const float    basePrio = std::isfinite(rawPrio) ? rawPrio : 0.0f;
            const auto     defIt    = state.deferredTicks.find(gathered.key);
            const uint32_t deferred = defIt != state.deferredTicks.end() ? defIt->second : 0u;
            const float    boost    = 1.0f + config.starvationBoostPerTick * static_cast<float>(deferred);
            const float    effPrio  = std::isfinite(basePrio * boost) ? (basePrio * boost) : 0.0f;
            candidates.push_back(Candidate{&gathered, effPrio, allowed});
        }

        std::sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
            if (a.effectivePriority != b.effectivePriority) {
                return a.effectivePriority > b.effectivePriority;
            }
            if (a.record->key.entity != b.record->key.entity) {
                return a.record->key.entity < b.record->key.entity;
            }
            return a.record->key.type < b.record->key.type;
        });

        outMessages.clear();
        uint32_t                     emitted         = 0;
        uint32_t                     totalBytes      = 0;
        uint32_t                     messageSequence = firstSequence == 0 ? 1u : firstSequence;
        uint32_t                     currentCount    = 0;
        std::vector<PendingSnapshot> builtPending;

        auto beginMessage = [&]() {
            if (messageSequence == 0) {
                messageSequence = 1u;
            }
            outMessages.emplace_back();
            std::vector<uint8_t> &msg = outMessages.back();
            ByteWriter            writer(msg);
            writer.U8(static_cast<uint8_t>(ReplicationMessage::Snapshot));
            writer.U8(repair ? SNAPSHOT_FLAG_FULL : 0u);
            writer.U32(messageSequence);
            writer.U32(baseSequence);
            writer.U16(0);

            PendingSnapshot pending;
            pending.sequence = messageSequence;
            builtPending.push_back(std::move(pending));
        };
        auto finishMessage = [&]() {
            std::vector<uint8_t> &msg = outMessages.back();
            msg[10]                   = static_cast<uint8_t>(currentCount & 0xFFu);
            msg[11]                   = static_cast<uint8_t>((currentCount >> 8u) & 0xFFu);
            if (config.enableCompression) {
                TryCompressSnapshotBody(msg, SNAPSHOT_HEADER_SIZE, config.compressionThresholdBytes);
            }
        };

        for (size_t idx = 0; idx < candidates.size(); ++idx) {
            const GatheredRecord &entry   = *candidates[idx].record;
            const RecordKey      &key     = entry.key;
            const FieldMask       allowed = candidates[idx].allowedFields;

            std::vector<uint8_t> payload;
            FieldMask            mask = 0;
            if (entry.fieldCount > 0) {
                if (entry.fieldCount > MAX_FIELD_COUNT) {
                    continue;
                }
                const auto                     &fields = entry.Fields();
                const auto                      baseIt = state.fieldBaseline.find(key);
                const std::vector<NetByteBlob> *basePtr =
                    (baseIt != state.fieldBaseline.end() && baseIt->second.size() == entry.fieldCount)
                        ? &baseIt->second
                        : nullptr;
                const FieldMask fullMask = entry.fieldCount == MAX_FIELD_COUNT
                                               ? ~static_cast<FieldMask>(0)
                                               : ((static_cast<FieldMask>(1) << entry.fieldCount) - 1);
                if (repair || basePtr == nullptr) {
                    mask = fullMask & allowed;
                } else {
                    for (uint32_t f = 0; f < entry.fieldCount; ++f) {
                        const FieldMask bit = static_cast<FieldMask>(1) << f;
                        if ((allowed & bit) != 0 && (*basePtr)[f] != fields[f]) {
                            mask |= bit;
                        }
                    }
                }
                if (mask == 0) {
                    continue;
                }
                bool       fieldOversized = false;
                ByteWriter payloadWriter(payload);
                for (uint32_t f = 0; f < entry.fieldCount; ++f) {
                    if ((mask >> f) & 1u) {
                        const auto span = fields[f].Span();
                        if (span.size() > MAX_WIRE_BLOB_SIZE) {
                            fieldOversized = true;
                            break;
                        }
                        payloadWriter.U16(static_cast<uint16_t>(span.size()));
                        payloadWriter.Bytes(span);
                    }
                }
                if (fieldOversized) {
                    continue;
                }
            } else {
                const NetByteBlob &full = entry.Full();
                const auto         span = full.Span();
                if (span.size() > MAX_WIRE_BLOB_SIZE) {
                    continue;
                }
                const auto it      = state.baseline.find(key);
                const bool changed = repair || it == state.baseline.end() || it->second != full;
                if (!changed) {
                    continue;
                }
                mask = repair ? ~static_cast<FieldMask>(0) : entry.dirty;
                payload.reserve(2 + span.size());
                ByteWriter payloadWriter(payload);
                payloadWriter.U16(static_cast<uint16_t>(span.size()));
                payloadWriter.Bytes(span);
            }

            const uint32_t recordSize = static_cast<uint32_t>(8 + 4 + 8 + payload.size());
            if (SNAPSHOT_HEADER_SIZE + recordSize > config.maxMessageBytes) {
                continue;
            }

            const bool overEntities = emitted >= config.maxEntitiesPerSnapshot;
            const bool overBytes    = (emitted > 0 && totalBytes + recordSize > config.bandwidthBudgetBytes);
            if (overEntities || overBytes) {
                ++state.deferredTicks[key];
                continue;
            }

            if (outMessages.empty()) {
                beginMessage();
            } else if (currentCount > 0 &&
                       (currentCount >= 0xFFFFu || outMessages.back().size() + recordSize > config.maxMessageBytes)) {
                finishMessage();
                ++messageSequence;
                if (messageSequence == 0) {
                    messageSequence = 1u;
                }
                beginMessage();
                currentCount = 0;
            }

            std::vector<uint8_t> &msg = outMessages.back();
            ByteWriter            writer(msg);
            writer.U64(key.entity);
            writer.U32(key.type);
            writer.U64(mask);
            writer.Bytes(payload);

            PendingRecord pendingRec;
            pendingRec.key        = key;
            pendingRec.fieldCount = entry.fieldCount;
            pendingRec.mask       = mask;
            pendingRec.revision   = entry.revision;
            if (entry.fieldCount > 0) {
                const auto &fields = entry.Fields();
                auto       &base   = state.fieldBaseline[key];
                if (base.size() != entry.fieldCount) {
                    base.assign(entry.fieldCount, {});
                }
                pendingRec.fields.resize(entry.fieldCount);
                for (uint32_t f = 0; f < entry.fieldCount; ++f) {
                    if ((mask >> f) & 1u) {
                        base[f]              = fields[f];
                        pendingRec.fields[f] = fields[f];
                    }
                }
            } else {
                const auto &full    = entry.Full();
                state.baseline[key] = full;
                pendingRec.full     = full;
            }
            state.baselineRevision[key] = entry.revision;
            state.deferredTicks.erase(key);
            builtPending.back().records.push_back(std::move(pendingRec));

            ++currentCount;
            ++emitted;
            totalBytes += recordSize;
        }

        if (emitted > 0) {
            finishMessage();
            state.hasBaseline = true;
            state.lastSent    = messageSequence;
            state.ticksSinceAck++;
            const uint32_t maxWindow = config.pendingSnapshotWindow > 0 ? config.pendingSnapshotWindow : 64u;
            for (auto &pending : builtPending) {
                state.pendingSnapshots.push_back(std::move(pending));
                while (state.pendingSnapshots.size() > maxWindow) {
                    // Roll back evicted unacked snapshot so lost mutations re-emit instead of desyncing forever.
                    const PendingSnapshot evicted = std::move(state.pendingSnapshots.front());
                    state.pendingSnapshots.pop_front();
                    RollbackPendingRecords(state, evicted);
                }
            }
        } else if (state.hasBaseline && state.lastSent != state.lastAck && SeqGreater(state.lastSent, state.lastAck)) {
            state.ticksSinceAck++;
        }
    }

    void SnapshotCodec::BuildState(IReplicationSource &source, ConnectionState &state, const ReplicationConfig &config,
                                   SnapshotSequence sequence, std::vector<uint8_t> &out)
    {
        std::vector<std::vector<uint8_t>> messages;
        BuildStateMessages(source, state, config, sequence, INVALID_CONNECTION_ID, messages);
        out = messages.empty() ? std::vector<uint8_t>{} : std::move(messages.front());
    }

    void SnapshotCodec::BuildStateMessages(IReplicationSource &source, ConnectionState &state,
                                           const ReplicationConfig &config, SnapshotSequence firstSequence,
                                           ConnectionId viewer, std::vector<std::vector<uint8_t>> &outMessages,
                                           EncodedRecordCache *cache)
    {
        const bool        repair = !state.hasBaseline || state.ticksSinceAck > config.baselineRepairTicks;
        TickSnapshotFrame frame;
        source.ForEachRecord([&](IReplicationRecord &record) {
            const RecordKey key      = EncodedRecordCache::MakeKey(record.Entity(), record.Type());
            const uint32_t  revision = record.Revision();
            if (!repair && revision != 0) {
                const auto it = state.baselineRevision.find(key);
                if (it != state.baselineRevision.end() && it->second == revision) {
                    return;
                }
            }
            GatheredRecord gathered;
            EncodeRecordInto(record, key, gathered, cache);
            frame.records.push_back(std::move(gathered));
        });
        BuildStateMessagesFromFrame(frame, source, state, config, firstSequence, viewer, outMessages, nullptr);
    }

    ApplyStateResult SnapshotCodec::ApplyStateEx(IReplicationSource &source, std::span<const uint8_t> data,
                                                 SnapshotSequence &sequenceOut)
    {
        ByteReader         reader(data);
        ReplicationMessage messageType = ReplicationMessage::Snapshot;
        if (!ReadEnumChecked(reader, messageType, ReplicationMessage::Snapshot) ||
            messageType != ReplicationMessage::Snapshot) {
            return ApplyStateResult::Malformed;
        }
        uint8_t  flags        = 0;
        uint32_t sequence     = 0;
        uint32_t baseSequence = 0;
        uint16_t count        = 0;
        if (!reader.U8(flags) || (flags & ~SNAPSHOT_VALID_FLAGS) != 0u || !reader.U32(sequence) ||
            !reader.U32(baseSequence) || !reader.U16(count)) {
            return ApplyStateResult::Malformed;
        }
        (void)baseSequence;

        std::vector<uint8_t>      decompressedBody;
        ByteReader               *bodyReader = &reader;
        std::optional<ByteReader> decompressedReader;
        if ((flags & SNAPSHOT_FLAG_COMPRESSED) != 0u) {
#if defined(SKY_NETWORK_LZ4)
            uint32_t rawSize = 0;
            if (!reader.U32(rawSize) || rawSize == 0u || rawSize > MAX_SNAPSHOT_UNCOMPRESSED_BYTES) {
                return ApplyStateResult::Malformed;
            }
            const auto compressedSpan = reader.Rest();
            if (compressedSpan.empty() || compressedSpan.size() > MAX_SNAPSHOT_UNCOMPRESSED_BYTES) {
                return ApplyStateResult::Malformed;
            }
            // Reject extreme expansion ratios (>256x) before allocating decompression buffer.
            if (static_cast<uint64_t>(rawSize) > static_cast<uint64_t>(compressedSpan.size()) * 256ull + 1024ull) {
                return ApplyStateResult::Malformed;
            }
            decompressedBody.resize(rawSize);
            const int decoded = LZ4_decompress_safe(
                reinterpret_cast<const char *>(compressedSpan.data()),
                reinterpret_cast<char *>(decompressedBody.data()),
                static_cast<int>(compressedSpan.size()), static_cast<int>(rawSize));
            if (decoded != static_cast<int>(rawSize)) {
                return ApplyStateResult::Malformed;
            }
            decompressedReader.emplace(decompressedBody);
            bodyReader = &(*decompressedReader);
#else
            return ApplyStateResult::Malformed;
#endif
        }

        // Phase 1: parse and validate every record without mutating simulation state.
        struct ParsedField {
            uint32_t                 index = 0;
            std::span<const uint8_t> data;
        };
        struct ParsedRecord {
            uint64_t                 entity     = 0;
            uint32_t                 typeId     = 0;
            uint32_t                 fieldCount = 0;
            std::span<const uint8_t> wholeData;
            std::vector<ParsedField> fields;
        };

        if (bodyReader->Remaining() < static_cast<size_t>(count) * 20u) {
            return ApplyStateResult::Malformed;
        }

        std::vector<ParsedRecord> parsed;
        parsed.reserve(count);
        std::vector<RecordKey> createdInPhase1;
        auto                   rollbackCreated = [&]() {
            for (const RecordKey &createdKey : createdInPhase1) {
                (void)source.DestroyReplica(createdKey.entity, createdKey.type);
            }
        };

        for (uint16_t i = 0; i < count; ++i) {
            uint64_t entity = 0;
            uint32_t typeId = 0;
            uint64_t mask   = 0;
            if (!bodyReader->U64(entity) || !bodyReader->U32(typeId) || !bodyReader->U64(mask)) {
                rollbackCreated();
                return ApplyStateResult::Malformed;
            }
            IReplicationRecord *record = source.FindReplica(entity, typeId);
            if (record == nullptr) {
                record = source.CreateReplica(entity, typeId);
                if (record != nullptr) {
                    createdInPhase1.push_back(RecordKey{entity, typeId});
                }
            }
            if (record == nullptr) {
                rollbackCreated();
                return ApplyStateResult::ReplicaNotReady;
            }
            const uint32_t fieldCount = record->FieldCount();
            if (fieldCount > MAX_FIELD_COUNT) {
                rollbackCreated();
                return ApplyStateResult::Malformed;
            }

            ParsedRecord entry;
            entry.entity     = entity;
            entry.typeId     = typeId;
            entry.fieldCount = fieldCount;

            if (fieldCount > 0) {
                if (fieldCount < MAX_FIELD_COUNT && (mask >> fieldCount) != 0u) {
                    rollbackCreated();
                    return ApplyStateResult::Malformed;
                }
                for (uint32_t f = 0; f < fieldCount; ++f) {
                    if ((mask >> f) & 1u) {
                        uint16_t                 size = 0;
                        std::span<const uint8_t> fieldData;
                        if (!bodyReader->U16(size) || !bodyReader->Bytes(size, fieldData)) {
                            rollbackCreated();
                            return ApplyStateResult::Malformed;
                        }
                        entry.fields.push_back(ParsedField{f, fieldData});
                    }
                }
            } else {
                uint16_t size = 0;
                if (!bodyReader->U16(size) || !bodyReader->Bytes(size, entry.wholeData)) {
                    rollbackCreated();
                    return ApplyStateResult::Malformed;
                }
            }
            parsed.push_back(std::move(entry));
        }

        if (!bodyReader->Ok() || !bodyReader->Rest().empty()) {
            rollbackCreated();
            return ApplyStateResult::Malformed;
        }

        // Phase 2: commit validated records via fresh replica lookups (safe against shared scratch records).
        for (const auto &entry : parsed) {
            IReplicationRecord *record = source.FindReplica(entry.entity, entry.typeId);
            if (record == nullptr) {
                record = source.CreateReplica(entry.entity, entry.typeId);
            }
            if (record == nullptr) {
                rollbackCreated();
                return ApplyStateResult::ReplicaNotReady;
            }
            if (entry.fieldCount > 0) {
                for (const auto &field : entry.fields) {
                    if (!record->TryApplyField(field.index, field.data)) {
                        rollbackCreated();
                        return ApplyStateResult::Malformed;
                    }
                }
            } else {
                if (!record->TryApply(entry.wholeData)) {
                    rollbackCreated();
                    return ApplyStateResult::Malformed;
                }
            }
        }

        sequenceOut = sequence;
        return ApplyStateResult::Ok;
    }

    bool SnapshotCodec::ApplyState(IReplicationSource &source, std::span<const uint8_t> data,
                                   SnapshotSequence &sequenceOut)
    {
        return ApplyStateEx(source, data, sequenceOut) == ApplyStateResult::Ok;
    }

    bool SnapshotCodec::ParseState(std::span<const uint8_t> data, SnapshotSequence &sequenceOut, bool &fullOut)
    {
        SnapshotSequence baseSeq = 0;
        return ParseState(data, sequenceOut, baseSeq, fullOut);
    }

    bool SnapshotCodec::ParseState(std::span<const uint8_t> data, SnapshotSequence &sequenceOut,
                                   SnapshotSequence &baseSequenceOut, bool &fullOut)
    {
        if (data.size() < SNAPSHOT_HEADER_SIZE) {
            return false;
        }
        ByteReader         reader(data);
        ReplicationMessage messageType  = ReplicationMessage::Snapshot;
        uint8_t            flags        = 0;
        uint32_t           sequence     = 0;
        uint32_t           baseSequence = 0;
        if (!ReadEnumChecked(reader, messageType, ReplicationMessage::Snapshot) ||
            messageType != ReplicationMessage::Snapshot) {
            return false;
        }
        if (!reader.U8(flags) || (flags & ~SNAPSHOT_VALID_FLAGS) != 0u || !reader.U32(sequence) ||
            !reader.U32(baseSequence)) {
            return false;
        }
        sequenceOut     = sequence;
        baseSequenceOut = baseSequence;
        fullOut         = (flags & SNAPSHOT_FLAG_FULL) != 0u;
        return true;
    }

    void SnapshotCodec::Acknowledge(ConnectionState &state, SnapshotSequence sequence, uint32_t ackBitfield)
    {
        if (!state.hasBaseline || sequence == 0 || SeqGreater(sequence, state.lastSent)) {
            return;
        }

        auto isConfirmed = [sequence, ackBitfield](SnapshotSequence seq) -> bool {
            if (seq == sequence) {
                return true;
            }
            if (SeqGreater(sequence, seq)) {
                const uint32_t diff = sequence - seq;
                return diff <= 32u && (((ackBitfield >> (diff - 1u)) & 1u) != 0u);
            }
            return false;
        };

        std::vector<PendingSnapshot> dropped;
        std::deque<PendingSnapshot>  remaining;
        bool                         confirmedAny = false;

        while (!state.pendingSnapshots.empty()) {
            PendingSnapshot pending = std::move(state.pendingSnapshots.front());
            state.pendingSnapshots.pop_front();

            if (SeqGreater(pending.sequence, sequence)) {
                remaining.push_back(std::move(pending));
                continue;
            }
            if (isConfirmed(pending.sequence)) {
                confirmedAny = true;
                for (const auto &rec : pending.records) {
                    if (rec.fieldCount > 0 && rec.fieldCount <= MAX_FIELD_COUNT) {
                        auto &acked = state.ackedFieldBaseline[rec.key];
                        if (acked.size() != rec.fieldCount) {
                            acked.assign(rec.fieldCount, {});
                        }
                        for (uint32_t f = 0; f < rec.fieldCount; ++f) {
                            if ((rec.mask >> f) & 1u) {
                                acked[f] = rec.fields[f];
                            }
                        }
                    } else {
                        state.ackedBaseline[rec.key] = rec.full;
                    }
                }
            } else {
                dropped.push_back(std::move(pending));
            }
        }
        state.pendingSnapshots = std::move(remaining);

        for (const auto &lost : dropped) {
            RollbackPendingRecords(state, lost);
        }

        const bool advancedAck = (state.lastAck == 0) || SeqGreater(sequence, state.lastAck);
        if (advancedAck) {
            state.lastAck = sequence;
        }
        if (advancedAck || confirmedAny) {
            state.ticksSinceAck = 0;
        }
    }

    void SnapshotCodec::RollbackPendingSequence(ConnectionState &state, SnapshotSequence sequence)
    {
        for (auto it = state.pendingSnapshots.begin(); it != state.pendingSnapshots.end(); ++it) {
            if (it->sequence == sequence) {
                const PendingSnapshot lost = std::move(*it);
                state.pendingSnapshots.erase(it);
                RollbackPendingRecords(state, lost);
                return;
            }
        }
    }

    void SnapshotCodec::ForgetRecord(ConnectionState &state, const RecordKey &key)
    {
        state.baseline.erase(key);
        state.fieldBaseline.erase(key);
        state.baselineRevision.erase(key);
        state.ackedBaseline.erase(key);
        state.ackedFieldBaseline.erase(key);
        state.deferredTicks.erase(key);
    }

    void SnapshotCodec::ForgetEntity(ConnectionState &state, ReplicatedEntityId entity)
    {
        auto eraseByEntity = [entity](auto &map) {
            for (auto it = map.begin(); it != map.end();) {
                if (it->first.entity == entity) {
                    it = map.erase(it);
                } else {
                    ++it;
                }
            }
        };
        eraseByEntity(state.baseline);
        eraseByEntity(state.fieldBaseline);
        eraseByEntity(state.baselineRevision);
        eraseByEntity(state.ackedBaseline);
        eraseByEntity(state.ackedFieldBaseline);
        eraseByEntity(state.deferredTicks);
    }

    void SnapshotCodec::BuildSpawn(ReplicatedEntityId entity, ReplicationTypeId type, std::span<const uint8_t> full,
                                   std::vector<uint8_t> &out)
    {
        out.clear();
        if (full.size() > MAX_WIRE_BLOB_SIZE) {
            return;
        }
        ByteWriter writer(out);
        writer.U8(static_cast<uint8_t>(ReplicationMessage::Spawn));
        writer.U64(entity);
        writer.U32(type);
        writer.U16(static_cast<uint16_t>(full.size()));
        writer.Bytes(full);
    }

    void SnapshotCodec::BuildDespawn(ReplicatedEntityId entity, ReplicationTypeId type, std::vector<uint8_t> &out)
    {
        out.clear();
        ByteWriter writer(out);
        writer.U8(static_cast<uint8_t>(ReplicationMessage::Despawn));
        writer.U64(entity);
        writer.U32(type);
    }

    void SnapshotCodec::BuildAck(SnapshotSequence sequence, std::vector<uint8_t> &out)
    {
        BuildAck(sequence, 0xFFFFFFFFu, out);
    }

    void SnapshotCodec::BuildAck(SnapshotSequence sequence, uint32_t ackBitfield, std::vector<uint8_t> &out)
    {
        out.clear();
        ByteWriter writer(out);
        writer.U8(static_cast<uint8_t>(ReplicationMessage::Ack));
        writer.U32(sequence);
        writer.U32(ackBitfield);
    }

    bool SnapshotCodec::ParseEvent(std::span<const uint8_t> data, ReplicationMessage &typeOut,
                                   ReplicatedEntityId &entityOut, ReplicationTypeId &typeIdOut,
                                   std::span<const uint8_t> &payloadOut)
    {
        ByteReader         reader(data);
        ReplicationMessage parsedType = ReplicationMessage::Snapshot;
        if (!ReadEnumChecked(reader, parsedType, ReplicationMessage::Snapshot)) {
            return false;
        }
        uint64_t entity = 0;
        uint32_t typeId = 0;
        if (parsedType == ReplicationMessage::Despawn) {
            if (!reader.U64(entity) || !reader.U32(typeId) || !reader.Rest().empty()) {
                return false;
            }
            typeOut    = parsedType;
            entityOut  = entity;
            typeIdOut  = typeId;
            payloadOut = {};
            return true;
        }
        if (parsedType == ReplicationMessage::Spawn) {
            uint16_t                 size = 0;
            std::span<const uint8_t> parsedPayload;
            if (!reader.U64(entity) || !reader.U32(typeId) || !reader.U16(size) || !reader.Bytes(size, parsedPayload) ||
                !reader.Rest().empty()) {
                return false;
            }
            typeOut    = parsedType;
            entityOut  = entity;
            typeIdOut  = typeId;
            payloadOut = parsedPayload;
            return true;
        }
        return false;
    }

    bool SnapshotCodec::ParseAck(std::span<const uint8_t> data, SnapshotSequence &sequenceOut)
    {
        uint32_t bitfield = 0;
        return ParseAck(data, sequenceOut, bitfield);
    }

    bool SnapshotCodec::ParseAck(std::span<const uint8_t> data, SnapshotSequence &sequenceOut, uint32_t &ackBitfieldOut)
    {
        ByteReader         reader(data);
        ReplicationMessage messageType = ReplicationMessage::Snapshot;
        uint32_t           sequence    = 0;
        if (!ReadEnumChecked(reader, messageType, ReplicationMessage::Snapshot) ||
            messageType != ReplicationMessage::Ack) {
            return false;
        }
        if (!reader.U32(sequence)) {
            return false;
        }
        uint32_t bitfield = 0xFFFFFFFFu;
        if (reader.Remaining() == 4u) {
            if (!reader.U32(bitfield)) {
                return false;
            }
        } else if (reader.Remaining() != 0u) {
            return false;
        }
        sequenceOut    = sequence;
        ackBitfieldOut = bitfield;
        return true;
    }

    bool SnapshotCodec::IsCompressionAvailable()
    {
#if defined(SKY_NETWORK_LZ4)
        return true;
#else
        return false;
#endif
    }

} // namespace sky::net
