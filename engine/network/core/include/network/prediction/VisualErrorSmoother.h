//
// Created on 2026/12/13.
//

#pragma once

#include <network/prediction/PredictionTypes.h>

#include <cmath>

namespace sky::net {

    // Decays residual reconciliation error as a display-only offset without altering logical state.
    class VisualErrorSmoother {
    public:
        // Adds a reconciliation delta (prevLogical - correctedLogical). Returns false if snapped to zero.
        bool AddCorrection(const PredictionVec3 &delta, float snapThreshold, float epsilon = 0.001f)
        {
            if (!std::isfinite(delta.x) || !std::isfinite(delta.y) || !std::isfinite(delta.z) ||
                !std::isfinite(snapThreshold) || !std::isfinite(epsilon)) {
                offset = {};
                return false;
            }
            const PredictionVec3 combined = offset + delta;
            const float          dist     = combined.Length();
            if (!std::isfinite(dist) || dist <= epsilon) {
                offset = {};
                return true;
            }
            if (snapThreshold > 0.0f && dist > snapThreshold) {
                offset = {};
                return false;
            }
            offset = combined;
            return true;
        }

        void Update(double deltaSeconds, float timeConstant, float epsilon = 0.001f)
        {
            if (!std::isfinite(deltaSeconds) || deltaSeconds <= 0.0) {
                return;
            }
            if (!std::isfinite(timeConstant) || timeConstant <= 0.0f) {
                offset = {};
                return;
            }
            const float factor = std::exp(static_cast<float>(-deltaSeconds / static_cast<double>(timeConstant)));
            offset             = offset * factor;
            if (!std::isfinite(offset.x) || !std::isfinite(offset.y) || !std::isfinite(offset.z) ||
                offset.Length() <= epsilon) {
                offset = {};
            }
        }

        void Reset() { offset = {}; }

        const PredictionVec3 &CurrentOffset() const { return offset; }
        bool                  HasOffset() const { return offset.LengthSquared() > 0.0f; }

    private:
        PredictionVec3 offset;
    };

} // namespace sky::net
