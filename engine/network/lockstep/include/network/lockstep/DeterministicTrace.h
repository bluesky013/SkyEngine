//
// Created on 2026/12/13.
//

#pragma once

#include <network/detail/ByteCodec.h>
#include <network/lockstep/LockstepTypes.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky::net {

    struct TraceEntry {
        LockstepFrame frame     = 0;
        uint64_t      stateHash = 0;
    };

    struct TraceDiff {
        bool          equal               = true;
        LockstepFrame firstDivergentFrame = 0;
        uint64_t      hashA               = 0;
        uint64_t      hashB               = 0;
        size_t        comparedFrames      = 0;
    };

    // Records per-frame deterministic simulation state hashes for cross-peer / cross-platform trace diffing.
    class DeterministicTraceRecorder {
    public:
        void Record(LockstepFrame frame, uint64_t stateHash)
        {
            const auto it = frameIndex.find(frame);
            if (it != frameIndex.end()) {
                entries[it->second].stateHash = stateHash;
                return;
            }
            frameIndex[frame] = entries.size();
            entries.push_back(TraceEntry{frame, stateHash});
        }

        const std::vector<TraceEntry> &Entries() const { return entries; }
        void Clear()
        {
            entries.clear();
            frameIndex.clear();
        }

        void Serialize(std::vector<uint8_t> &out) const
        {
            out.clear();
            ByteWriter writer(out);
            writer.U32(static_cast<uint32_t>(entries.size()));
            for (const auto &entry : entries) {
                writer.U64(entry.frame);
                writer.U64(entry.stateHash);
            }
        }

        bool Deserialize(std::span<const uint8_t> data)
        {
            ByteReader reader(data);
            uint32_t   count = 0;
            if (!reader.U32(count)) {
                return false;
            }
            std::vector<TraceEntry> parsed;
            parsed.reserve(count);
            for (uint32_t i = 0; i < count; ++i) {
                TraceEntry e;
                if (!reader.U64(e.frame) || !reader.U64(e.stateHash)) {
                    return false;
                }
                parsed.push_back(e);
            }
            if (!reader.Rest().empty()) {
                return false;
            }
            Clear();
            for (const auto &e : parsed) {
                Record(e.frame, e.stateHash);
            }
            return true;
        }

    private:
        std::vector<TraceEntry>                   entries;
        std::unordered_map<LockstepFrame, size_t> frameIndex;
    };

    // Compares two recorded traces in ascending frame order and reports the first divergent frame.
    inline TraceDiff CompareTraces(std::span<const TraceEntry> a, std::span<const TraceEntry> b)
    {
        std::vector<TraceEntry> sortedA(a.begin(), a.end());
        std::vector<TraceEntry> sortedB(b.begin(), b.end());
        auto cmp = [](const TraceEntry &lhs, const TraceEntry &rhs) { return lhs.frame < rhs.frame; };
        std::sort(sortedA.begin(), sortedA.end(), cmp);
        std::sort(sortedB.begin(), sortedB.end(), cmp);

        TraceDiff diff;
        const size_t minCount = std::min(sortedA.size(), sortedB.size());
        for (size_t i = 0; i < minCount; ++i) {
            ++diff.comparedFrames;
            if (sortedA[i].frame != sortedB[i].frame || sortedA[i].stateHash != sortedB[i].stateHash) {
                diff.equal               = false;
                diff.firstDivergentFrame = std::min(sortedA[i].frame, sortedB[i].frame);
                diff.hashA               = sortedA[i].stateHash;
                diff.hashB               = sortedB[i].stateHash;
                return diff;
            }
        }
        if (sortedA.size() != sortedB.size()) {
            diff.equal               = false;
            diff.firstDivergentFrame = sortedA.size() > minCount ? sortedA[minCount].frame : sortedB[minCount].frame;
            diff.hashA               = sortedA.size() > minCount ? sortedA[minCount].stateHash : 0u;
            diff.hashB               = sortedB.size() > minCount ? sortedB[minCount].stateHash : 0u;
        }
        return diff;
    }

} // namespace sky::net
