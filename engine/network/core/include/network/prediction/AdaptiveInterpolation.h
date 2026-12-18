//
// Created on 2026/12/13.
//

#pragma once

#include <network/replication/ReplicationInterpolation.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>

namespace sky::net {

    // Wraps SnapshotInterpolationBuffer with EWMA arrival-jitter estimation for remote entities.
    class AdaptiveInterpolationBuffer {
    public:
        struct Config {
            double minDelaySeconds  = 0.05;
            double maxDelaySeconds  = 0.25;
            double jitterMultiplier = 2.0;
            double ewmaAlpha        = 0.125;
        };

        AdaptiveInterpolationBuffer() = default;

        explicit AdaptiveInterpolationBuffer(const Config &cfg) : config(cfg)
        {
            if (!std::isfinite(config.minDelaySeconds) || config.minDelaySeconds < 0.0) {
                config.minDelaySeconds = 0.0;
            }
            if (!std::isfinite(config.maxDelaySeconds) || config.maxDelaySeconds < config.minDelaySeconds) {
                config.maxDelaySeconds = config.minDelaySeconds;
            }
            if (!std::isfinite(config.jitterMultiplier) || config.jitterMultiplier < 0.0) {
                config.jitterMultiplier = 0.0;
            }
            if (!std::isfinite(config.ewmaAlpha) || config.ewmaAlpha <= 0.0 || config.ewmaAlpha > 1.0) {
                config.ewmaAlpha = 0.125;
            }
            currentDelay = config.minDelaySeconds;
        }

        void Push(double arrivalTimeSeconds, std::span<const uint8_t> payload)
        {
            if (!std::isfinite(arrivalTimeSeconds)) {
                return;
            }
            if (hasLastArrival) {
                if (arrivalTimeSeconds <= lastArrivalTime) {
                    return;
                }
                const double interval = arrivalTimeSeconds - lastArrivalTime;
                if (!hasIntervalEstimate) {
                    expectedInterval    = interval;
                    jitterEstimate      = 0.0;
                    hasIntervalEstimate = true;
                } else {
                    const double diff = std::fabs(interval - expectedInterval);
                    expectedInterval  = expectedInterval + config.ewmaAlpha * (interval - expectedInterval);
                    jitterEstimate    = jitterEstimate + config.ewmaAlpha * (diff - jitterEstimate);
                }
                const double rawDelay = expectedInterval * 1.5 + config.jitterMultiplier * jitterEstimate;
                currentDelay          = std::clamp(rawDelay, config.minDelaySeconds, config.maxDelaySeconds);
            }
            lastArrivalTime = arrivalTimeSeconds;
            hasLastArrival  = true;
            buffer.Push(arrivalTimeSeconds, payload);
        }

        double Alpha(double nowSeconds) const { return buffer.Alpha(nowSeconds, currentDelay); }
        double RenderDelay() const { return currentDelay; }
        double JitterEstimate() const { return jitterEstimate; }

        bool                     HasPrevious() const { return buffer.HasPrevious(); }
        bool                     HasCurrent() const { return buffer.HasCurrent(); }
        std::span<const uint8_t> Previous() const { return buffer.Previous(); }
        std::span<const uint8_t> Current() const { return buffer.Current(); }

    private:
        Config                      config;
        SnapshotInterpolationBuffer buffer;
        double                      lastArrivalTime     = 0.0;
        double                      expectedInterval    = 0.0;
        double                      jitterEstimate      = 0.0;
        double                      currentDelay        = 0.05;
        bool                        hasLastArrival      = false;
        bool                        hasIntervalEstimate = false;
    };

} // namespace sky::net
