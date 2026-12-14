//
// Created on 2026/12/13.
//

#pragma once

#include <network/prediction/PredictionTypes.h>

#include <cstdint>
#include <deque>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky::net {

    // Server-side bounded pose history per entity for lag-compensated hit/query rewind.
    class RewindHistoryBuffer {
    public:
        struct Sample {
            double               timestampSec = 0.0;
            PredictionVec3       position;
            std::vector<uint8_t> state;
        };

        explicit RewindHistoryBuffer(double maxWindowSeconds = 0.25) : maxWindow(maxWindowSeconds) {}

        void SetMaxWindowSeconds(double seconds) { maxWindow = seconds > 0.0 ? seconds : 0.0; }
        double GetMaxWindowSeconds() const { return maxWindow; }

        void Record(ReplicatedEntityId entity, double timestampSec, const PredictionVec3 &position,
                    std::span<const uint8_t> state = {})
        {
            auto &ring = entities[entity];
            if (!ring.empty() && timestampSec < ring.back().timestampSec) {
                return;
            }
            Sample sample;
            sample.timestampSec = timestampSec;
            sample.position     = position;
            sample.state.assign(state.begin(), state.end());
            ring.push_back(std::move(sample));

            const double cutoff = timestampSec - maxWindow;
            while (ring.size() > 2u && ring.front().timestampSec < cutoff) {
                ring.pop_front();
            }
        }

        // Linearly interpolates position between bracketing samples; clamps to [oldest, newest].
        bool SamplePositionAt(ReplicatedEntityId entity, double queryTimeSec, PredictionVec3 &outPosition) const
        {
            const auto it = entities.find(entity);
            if (it == entities.end() || it->second.empty()) {
                return false;
            }
            const auto &ring = it->second;
            if (queryTimeSec <= ring.front().timestampSec) {
                outPosition = ring.front().position;
                return true;
            }
            if (queryTimeSec >= ring.back().timestampSec) {
                outPosition = ring.back().position;
                return true;
            }
            for (size_t i = 1; i < ring.size(); ++i) {
                const Sample &a = ring[i - 1];
                const Sample &b = ring[i];
                if (queryTimeSec <= b.timestampSec) {
                    const double span = b.timestampSec - a.timestampSec;
                    const float  t    = span > 0.0 ? static_cast<float>((queryTimeSec - a.timestampSec) / span) : 1.0f;
                    outPosition = a.position + (b.position - a.position) * t;
                    return true;
                }
            }
            outPosition = ring.back().position;
            return true;
        }

        size_t SampleCount(ReplicatedEntityId entity) const
        {
            const auto it = entities.find(entity);
            return it == entities.end() ? 0u : it->second.size();
        }

        void RemoveEntity(ReplicatedEntityId entity) { entities.erase(entity); }
        void Clear() { entities.clear(); }

    private:
        double maxWindow = 0.25;
        std::unordered_map<ReplicatedEntityId, std::deque<Sample>> entities;
    };

} // namespace sky::net
