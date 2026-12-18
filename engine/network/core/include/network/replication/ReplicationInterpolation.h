//
// Created on 2026/09/25.
//

#pragma once

#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace sky::net {

    // Holds the two most recent strictly increasing snapshots and computes a clamped [0, 1] alpha.
    class SnapshotInterpolationBuffer {
    public:
        void Push(double time, std::span<const uint8_t> payload)
        {
            if (!std::isfinite(time)) {
                return;
            }
            if (hasCurrent) {
                if (time <= currentTime) {
                    return;
                }
                previous     = std::move(current);
                previousTime = currentTime;
                hasPrevious  = true;
            }
            current.assign(payload.begin(), payload.end());
            currentTime = time;
            hasCurrent  = true;
        }

        bool HasPrevious() const { return hasPrevious; }
        bool HasCurrent() const { return hasCurrent; }

        double Alpha(double now, double renderDelay = 0.0) const
        {
            if (!hasPrevious || currentTime <= previousTime || !std::isfinite(now) || !std::isfinite(renderDelay)) {
                return 1.0;
            }
            const double target = now - renderDelay;
            double       alpha  = (target - previousTime) / (currentTime - previousTime);
            if (!std::isfinite(alpha) || alpha > 1.0) {
                return 1.0;
            }
            if (alpha < 0.0) {
                return 0.0;
            }
            return alpha;
        }

        std::span<const uint8_t> Previous() const { return previous; }
        std::span<const uint8_t> Current() const { return current; }

    private:
        std::vector<uint8_t> previous;
        std::vector<uint8_t> current;
        double               previousTime = 0.0;
        double               currentTime  = 0.0;
        bool                 hasPrevious  = false;
        bool                 hasCurrent   = false;
    };

} // namespace sky::net
