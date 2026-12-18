//
// Created on 2026/12/15.
//

#include <network/replication/NetworkReplay.h>

#include <network/detail/ByteCodec.h>
#include <network/replication/ReplicationSnapshot.h>

#include <limits>

namespace sky::net {

    namespace {

        constexpr uint32_t REPLAY_MAGIC           = 0x52594B53u; // "SKYR"
        constexpr uint16_t REPLAY_VERSION         = 1u;
        constexpr uint32_t MAX_REPLAY_HZ          = 1000u;
        constexpr uint32_t MAX_REPLAY_FRAMES      = 1000000u;
        constexpr uint32_t MAX_REPLAY_FRAME_BYTES = 2u * 1024u * 1024u;
        constexpr size_t   MIN_FRAME_HEADER_BYTES = 9u; // u32 tick + u8 kind + u32 size

    } // namespace

    void ReplayRecorder::Begin(uint32_t inTickRateHz, size_t inMaxBytes)
    {
        tickRateHz        = (inTickRateHz > 0u && inTickRateHz <= MAX_REPLAY_HZ) ? inTickRateHz : 30u;
        maxBytes          = inMaxBytes;
        totalPayloadBytes = 0u;
        frames.clear();
    }

    bool ReplayRecorder::RecordSnapshot(uint32_t tick, std::span<const uint8_t> snapshotMessage)
    {
        return Record(tick, ReplayRecordKind::Snapshot, snapshotMessage);
    }

    bool ReplayRecorder::RecordEvent(uint32_t tick, std::span<const uint8_t> eventMessage)
    {
        return Record(tick, ReplayRecordKind::Event, eventMessage);
    }

    bool ReplayRecorder::Record(uint32_t tick, ReplayRecordKind kind, std::span<const uint8_t> payload)
    {
        if (payload.empty() || payload.size() > MAX_REPLAY_FRAME_BYTES || frames.size() >= MAX_REPLAY_FRAMES) {
            return false;
        }
        if (!frames.empty() && tick < frames.back().tick) {
            return false;
        }
        if (maxBytes > 0u && totalPayloadBytes + payload.size() > maxBytes) {
            return false;
        }
        ReplayFrame frame;
        frame.tick = tick;
        frame.kind = kind;
        frame.payload.assign(payload.begin(), payload.end());
        totalPayloadBytes += frame.payload.size();
        frames.push_back(std::move(frame));
        return true;
    }

    void ReplayRecorder::Finalize(std::vector<uint8_t> &out) const
    {
        out.clear();
        out.reserve(14u + frames.size() * MIN_FRAME_HEADER_BYTES + totalPayloadBytes);
        ByteWriter writer(out);
        writer.U32(REPLAY_MAGIC);
        writer.U16(REPLAY_VERSION);
        writer.U32(tickRateHz);
        writer.U32(static_cast<uint32_t>(frames.size()));
        for (const auto &frame : frames) {
            writer.U32(frame.tick);
            writer.U8(static_cast<uint8_t>(frame.kind));
            writer.U32(static_cast<uint32_t>(frame.payload.size()));
            writer.Bytes(frame.payload);
        }
    }

    bool ReplayPlayer::Load(std::span<const uint8_t> stream)
    {
        ByteReader reader(stream);
        uint32_t   magic   = 0;
        uint16_t   version = 0;
        uint32_t   hz      = 0;
        uint32_t   count   = 0;
        if (!reader.U32(magic) || magic != REPLAY_MAGIC || !reader.U16(version) || version != REPLAY_VERSION ||
            !reader.U32(hz) || hz == 0u || hz > MAX_REPLAY_HZ || !reader.U32(count) || count > MAX_REPLAY_FRAMES) {
            return false;
        }
        // Reject impossible frame counts before allocating vector memory.
        if (reader.Remaining() < static_cast<size_t>(count) * (MIN_FRAME_HEADER_BYTES + 1u)) {
            return false;
        }

        std::vector<ReplayFrame> parsed;
        parsed.reserve(count);
        uint32_t highestTick = 0;
        for (uint32_t i = 0; i < count; ++i) {
            ReplayFrame              frame;
            uint32_t                 size = 0;
            std::span<const uint8_t> bytes;
            if (!reader.U32(frame.tick) || !ReadEnumChecked(reader, frame.kind, ReplayRecordKind::Snapshot) ||
                !reader.U32(size) || size == 0u || size > MAX_REPLAY_FRAME_BYTES || !reader.Bytes(size, bytes)) {
                return false;
            }
            if (i > 0u && frame.tick < highestTick) {
                return false;
            }
            frame.payload.assign(bytes.begin(), bytes.end());
            highestTick = frame.tick;
            parsed.push_back(std::move(frame));
        }
        if (!reader.Rest().empty()) {
            return false;
        }

        tickRateHz = hz;
        maxTick    = highestTick;
        frames     = std::move(parsed);
        Reset();
        return true;
    }

    void ReplayPlayer::Reset()
    {
        currentTick = 0;
        cursor      = 0;
        tickClock   = ReplicationTick(tickRateHz);
    }

    bool ReplayPlayer::ApplyFrame(const ReplayFrame &frame, IReplicationSource &source)
    {
        if (frame.kind == ReplayRecordKind::Snapshot) {
            SnapshotSequence seq = 0;
            return SnapshotCodec::ApplyState(source, frame.payload, seq);
        }
        if (frame.kind == ReplayRecordKind::Event) {
            ReplicationMessage       msg    = ReplicationMessage::Ack;
            ReplicatedEntityId       entity = 0;
            ReplicationTypeId        type   = 0;
            std::span<const uint8_t> payload;
            if (!SnapshotCodec::ParseEvent(frame.payload, msg, entity, type, payload)) {
                return false;
            }
            if (msg == ReplicationMessage::Spawn) {
                IReplicationRecord *rec = source.FindReplica(entity, type);
                if (rec == nullptr) {
                    rec = source.CreateReplica(entity, type);
                }
                if (rec != nullptr) {
                    return rec->TryApply(payload);
                }
            } else if (msg == ReplicationMessage::Despawn) {
                return source.DestroyReplica(entity, type);
            }
        }
        return false;
    }

    uint32_t ReplayPlayer::Step(double deltaSeconds, IReplicationSource &source)
    {
        if (IsFinished()) {
            return 0u;
        }
        const uint32_t ticks = tickClock.Advance(deltaSeconds);
        if (ticks > std::numeric_limits<uint32_t>::max() - currentTick) {
            currentTick = std::numeric_limits<uint32_t>::max();
        } else {
            currentTick += ticks;
        }
        uint32_t applied = 0u;
        while (cursor < frames.size() && frames[cursor].tick <= currentTick) {
            if (ApplyFrame(frames[cursor], source)) {
                ++applied;
            }
            ++cursor;
        }
        return applied;
    }

    uint32_t ReplayPlayer::SeekToTick(uint32_t targetTick, IReplicationSource &source)
    {
        Reset();
        currentTick      = targetTick;
        uint32_t applied = 0u;
        while (cursor < frames.size() && frames[cursor].tick <= targetTick) {
            if (ApplyFrame(frames[cursor], source)) {
                ++applied;
            }
            ++cursor;
        }
        return applied;
    }

} // namespace sky::net
