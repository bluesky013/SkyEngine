//
// Created on 2026/12/13.
//

#pragma once

#include <network/NetworkChannels.h>
#include <network/NetworkTypes.h>
#include <network/replication/ReplicationTypes.h>

#include <cmath>
#include <cstdint>
#include <vector>

namespace sky::net {

    using InputSequence = uint32_t;

    enum class PredictionMessage : uint8_t {
        InputBundle = 1,
        AuthState   = 2,
        Count
    };

    struct PredictionVec3 {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;

        PredictionVec3 operator+(const PredictionVec3 &rhs) const
        {
            return {x + rhs.x, y + rhs.y, z + rhs.z};
        }

        PredictionVec3 operator-(const PredictionVec3 &rhs) const
        {
            return {x - rhs.x, y - rhs.y, z - rhs.z};
        }

        PredictionVec3 operator*(float s) const
        {
            return {x * s, y * s, z * s};
        }

        float LengthSquared() const
        {
            return x * x + y * y + z * z;
        }

        float Length() const
        {
            return std::sqrt(LengthSquared());
        }
    };

    struct InputCommand {
        InputSequence        sequence = 0;
        std::vector<uint8_t> payload;
    };

    struct PredictionConfig {
        double   fixedDeltaSeconds     = 1.0 / 30.0;
        // Number of recent unacknowledged inputs repeated in every unreliable input packet.
        uint32_t inputRedundancyCount  = 4;
        // Maximum unacknowledged inputs retained on the client.
        uint32_t maxInputHistory       = 128;
        // Maximum inputs replayed during a single reconciliation; exceeding falls back to full reset.
        uint32_t maxReplayInputs       = 64;
        // Server-side per-tick input application cap per entity (anti-speed-hack guard).
        uint32_t maxInputsPerTick      = 4;
        // Maximum single input payload size in bytes accepted by the server.
        uint32_t maxInputPayloadBytes  = 256;
        // Maximum queued future inputs buffered per entity on the server.
        uint32_t maxServerInputQueue   = 64;
        // Below this spatial error (meters), no visual smoothing offset is accumulated.
        float    errorEpsilon          = 0.001f;
        // Above this spatial error (meters), visual offset snaps immediately instead of blending.
        float    snapThreshold         = 4.0f;
        // Exponential decay time constant (seconds) for visual display error smoothing.
        float    smoothingTimeConstant = 0.1f;
        // Server-side lag compensation rewind window in seconds.
        double   rewindWindowSeconds   = 0.25;
    };

    struct PredictionStats {
        uint64_t inputsSent         = 0;
        uint64_t inputsApplied      = 0;
        uint64_t inputsDeduplicated = 0;
        uint64_t inputsRejected     = 0;
        uint64_t reconciliations    = 0;
        uint64_t replayedInputs     = 0;
        uint64_t snapCorrections    = 0;
        uint64_t protocolErrors     = 0;
    };

} // namespace sky::net
