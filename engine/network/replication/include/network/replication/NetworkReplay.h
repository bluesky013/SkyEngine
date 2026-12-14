//
// Created on 2026/12/15.
//

#pragma once

#include <network/replication/IReplicationSource.h>
#include <network/replication/ReplicationTick.h>

#include <cstdint>
#include <span>
#include <vector>

namespace sky::net {

    enum class ReplayRecordKind : uint8_t {
        Snapshot = 1,
        Event    = 2,
        Count
    };

    struct ReplayFrame {
        uint32_t             tick = 0;
        ReplayRecordKind     kind = ReplayRecordKind::Snapshot;
        std::vector<uint8_t> payload;
    };

    // Records replication snapshots and lifecycle events into a portable binary replay stream.
    class ReplayRecorder {
    public:
        void Begin(uint32_t inTickRateHz = 30, size_t inMaxBytes = 16u * 1024u * 1024u);
        bool RecordSnapshot(uint32_t tick, std::span<const uint8_t> snapshotMessage);
        bool RecordEvent(uint32_t tick, std::span<const uint8_t> eventMessage);
        void Finalize(std::vector<uint8_t> &out) const;

        size_t FrameCount() const { return frames.size(); }
        size_t TotalPayloadBytes() const { return totalPayloadBytes; }

    private:
        bool Record(uint32_t tick, ReplayRecordKind kind, std::span<const uint8_t> payload);

        uint32_t                 tickRateHz        = 30;
        size_t                   maxBytes          = 16u * 1024u * 1024u;
        size_t                   totalPayloadBytes = 0;
        std::vector<ReplayFrame> frames;
    };

    // Deterministically plays back a binary replay stream onto any IReplicationSource.
    class ReplayPlayer {
    public:
        bool Load(std::span<const uint8_t> stream);
        void Reset();

        // Advances playback by deltaSeconds at the recorded tick rate; returns frames applied.
        uint32_t Step(double deltaSeconds, IReplicationSource &source);

        // Resets and replays all frames with tick <= targetTick; returns frames applied.
        uint32_t SeekToTick(uint32_t targetTick, IReplicationSource &source);

        uint32_t TickRateHz() const { return tickRateHz; }
        uint32_t CurrentTick() const { return currentTick; }
        uint32_t MaxTick() const { return maxTick; }
        size_t   FrameCount() const { return frames.size(); }
        size_t   CursorIndex() const { return cursor; }
        bool     IsFinished() const { return cursor >= frames.size(); }

    private:
        bool ApplyFrame(const ReplayFrame &frame, IReplicationSource &source);

        uint32_t                 tickRateHz  = 30;
        uint32_t                 currentTick = 0;
        uint32_t                 maxTick     = 0;
        size_t                   cursor      = 0;
        ReplicationTick          tickClock{30};
        std::vector<ReplayFrame> frames;
    };

} // namespace sky::net
