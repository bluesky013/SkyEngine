//
// Created on 2026/10/01.
//

#pragma once

#include <cstdint>

namespace sky::net {

    // Match the engine physics math mode. Only `Exact` is acceptable for deterministic lockstep.
    enum class DeterministicMathMode : uint8_t {
        Fast = 0,
        Exact
    };

    enum class LockstepResult : uint8_t {
        Ok = 0,
        NonDeterministicMathMode,
        RollbackUnavailable,
        RollbackDepthExceeded,
        RollbackBudgetExceeded,
        InvalidArgument
    };

    struct LockstepStats {
        uint64_t rollbackCount           = 0;
        uint64_t rollbackFramesSimulated = 0;
        double   lastRollbackMs          = 0.0;
        double   maxRollbackMs           = 0.0;
        uint32_t budgetExceededResyncs   = 0;
        uint32_t desyncCount             = 0;
        uint32_t resyncCount             = 0;
    };

    struct LockstepConfig {
        uint32_t               tickRateHz = 30;
        uint32_t               inputDelayFrames = 2;
        uint32_t               rollbackMaxFrames = 8;
        uint32_t               hashCadenceFrames = 30;
        // Optional rollback CPU budget in milliseconds (0 disables budget cutoff).
        double                 rollbackBudgetMs = 0.0;
        DeterministicMathMode  mathMode = DeterministicMathMode::Exact;
        // Enables local prediction with rollback reconciliation; otherwise the peer waits for the
        // authoritative frame before advancing.
        bool                   enablePrediction = false;
    };

    inline LockstepResult ValidateLockstepConfig(const LockstepConfig &config)
    {
        if (config.tickRateHz == 0) {
            return LockstepResult::InvalidArgument;
        }
        if (config.mathMode != DeterministicMathMode::Exact) {
            return LockstepResult::NonDeterministicMathMode;
        }
        return LockstepResult::Ok;
    }

} // namespace sky::net
