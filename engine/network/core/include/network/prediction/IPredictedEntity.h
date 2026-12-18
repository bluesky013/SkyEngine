//
// Created on 2026/12/13.
//

#pragma once

#include <network/prediction/PredictionTypes.h>

#include <cstdint>
#include <span>
#include <vector>

namespace sky::net {

    // Opt-in contract for entities/components participating in client-side prediction and server input replay.
    class IPredictedEntity {
    public:
        virtual ~IPredictedEntity() = default;

        virtual void CapturePredictedState(std::vector<uint8_t> &out) const = 0;
        virtual bool RestorePredictedState(std::span<const uint8_t> state) = 0;
        virtual void SimulateInput(std::span<const uint8_t> input, double fixedDt) = 0;

        // Server-side input validation and clamping hook. Returning false rejects the input without simulating.
        virtual bool ValidateInput(std::span<const uint8_t> rawInput, std::vector<uint8_t> &sanitized) const
        {
            sanitized.assign(rawInput.begin(), rawInput.end());
            return true;
        }

        // Logical position used strictly for visual error smoothing and lag compensation sampling.
        virtual PredictionVec3 GetLogicalPosition() const { return {}; }
    };

} // namespace sky::net
