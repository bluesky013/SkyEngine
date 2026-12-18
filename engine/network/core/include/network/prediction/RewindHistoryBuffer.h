//
// Created on 2026/12/13.
//

#pragma once

#include <network/prediction/PredictionTypes.h>

#include <cmath>
#include <cstdint>
#include <deque>
#include <unordered_map>

namespace sky::net {

    // Server-side bounded pose history per entity for lag-compensated hit/query rewind.
    class RewindHistoryBuffer {
    public:
        static constexpr size_t MAX_SAMPLES_PER_ENTITY = 256u;

        struct Sample {
            double         timestampSec = 0.0;
            PredictionVec3 position;
        };

        explicit RewindHistoryBuffer(double maxWindowSeconds = 0.25)
            : maxWindow((std::isfinite(maxWindowSeconds) && maxWindowSeconds >= 0.0) ? maxWindowSeconds : 0.25)
        {
        }

        void SetMaxWindowSeconds(double seconds)
        {
            if (std::isfinite(seconds) && seconds >= 0.0) {
                maxWindow = seconds;
            }
        }

        double GetMaxWindowSeconds() const { return maxWindow; }

        void Record(ReplicatedEntityId entity, double timestampSec, const PredictionVec3 &position)
        {
            if (!std::isfinite(timestampSec) || !std::isfinite(position.x) || !std::isfinite(position.y) ||
                !std::isfinite(position.z)) {
                return;
            }
            auto &ring = entities[entity];
            if (!ring.empty()) {
                if (timestampSec < ring.back().timestampSec) {
                    return;
                }
                if (timestampSec == ring.back().timestampSec) {
                    ring.back().position = position;
                    return;
                }
            }
            ring.push_back(Sample{timestampSec, position});

            // Keep one sample at or before cutoff so queries inside [cutoff, now] retain their left bracket.
            const double cutoff = timestampSec - maxWindow;
            while (ring.size() > 2u && ring[1].timestampSec <= cutoff) {
                ring.pop_front();
            }
            while (ring.size() > MAX_SAMPLES_PER_ENTITY) {
                ring.pop_front();
            }
        }

        bool SamplePositionAt(ReplicatedEntityId entity, double queryTimeSec, PredictionVec3 &outPosition) const
        {
            if (!std::isfinite(queryTimeSec)) {
                return false;
            }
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
                    outPosition       = a.position + (b.position - a.position) * t;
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
        double                                                       maxWindow = 0.25;
        std::unordered_map<ReplicatedEntityId, std::deque<Sample>>   entities;
    };

} // namespace sky::net
