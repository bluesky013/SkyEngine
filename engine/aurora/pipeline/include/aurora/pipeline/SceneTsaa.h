//
// Created on 2026/12/06.
//

#pragma once

#include <aurora/pipeline/SceneTsaaConstants.h>
#include <aurora/renderer/RendererTypes.h>
#include <cmath>
#include <core/math/Vector2.h>
#include <optional>

namespace sky::aurora {
    enum class SceneTsaaMode : uint32_t { NONE, TSAA, END };
    enum class SceneTsaaDebug : uint32_t { COMPOSITE, MOTION, VALIDITY, REACTIVE, HISTORY_WEIGHT, RESET, JITTER_PHASE, REJECTION_REASON, END };
    enum class SceneTsaaRejectReason : uint32_t {
        ACCEPTED         = TSAA_REASON_ACCEPTED,
        NO_HISTORY       = TSAA_REASON_NO_HISTORY,
        INVALID_CURRENT  = TSAA_REASON_INVALID_CURRENT,
        INVALID_MOTION   = TSAA_REASON_INVALID_MOTION,
        OUT_OF_BOUNDS    = TSAA_REASON_OUT_OF_BOUNDS,
        INVALID_HISTORY  = TSAA_REASON_INVALID_HISTORY,
        DEPTH_MISMATCH   = TSAA_REASON_DEPTH_MISMATCH,
        REACTIVE         = TSAA_REASON_REACTIVE,
        UNKNOWN_RESPONSE = TSAA_REASON_UNKNOWN_RESPONSE,
        END              = TSAA_REASON_END
    };

    struct SceneTsaaSettings {
        static constexpr float MIN_HISTORY_WEIGHT = 0.f;
        static constexpr float MAX_HISTORY_WEIGHT = .97f;
        static constexpr float MIN_VARIANCE_GAMMA = .5f;
        static constexpr float MAX_VARIANCE_GAMMA = 2.f;
        static constexpr float MIN_SHARPEN        = 0.f;
        static constexpr float MAX_SHARPEN        = 1.f;

        SceneTsaaMode  mode          = SceneTsaaMode::NONE;
        float          historyWeight = .9f;
        float          varianceGamma = 1.f;
        float          sharpen       = 0.f;
        SceneTsaaDebug debug         = SceneTsaaDebug::COMPOSITE;
        bool           statistics    = false;

        bool IsValid() const noexcept
        {
            return mode < SceneTsaaMode::END && debug < SceneTsaaDebug::END && std::isfinite(historyWeight) &&
                   historyWeight >= MIN_HISTORY_WEIGHT && historyWeight <= MAX_HISTORY_WEIGHT && std::isfinite(varianceGamma) &&
                   varianceGamma >= MIN_VARIANCE_GAMMA && varianceGamma <= MAX_VARIANCE_GAMMA && std::isfinite(sharpen) &&
                   sharpen >= MIN_SHARPEN && sharpen <= MAX_SHARPEN;
        }
        bool SetMode(SceneTsaaMode value)
        {
            if (value >= SceneTsaaMode::END)
                return false;
            mode = value;
            return true;
        }
        bool SetHistoryWeight(float value)
        {
            if (!std::isfinite(value) || value < MIN_HISTORY_WEIGHT || value > MAX_HISTORY_WEIGHT)
                return false;
            historyWeight = value;
            return true;
        }
        bool SetVarianceGamma(float value)
        {
            if (!std::isfinite(value) || value < MIN_VARIANCE_GAMMA || value > MAX_VARIANCE_GAMMA)
                return false;
            varianceGamma = value;
            return true;
        }
        bool SetSharpen(float value)
        {
            if (!std::isfinite(value) || value < MIN_SHARPEN || value > MAX_SHARPEN)
                return false;
            sharpen = value;
            return true;
        }
        bool SetDebug(SceneTsaaDebug value)
        {
            if (value >= SceneTsaaDebug::END)
                return false;
            debug = value;
            return true;
        }
        SceneTsaaMode GetMode() const
        {
            return mode;
        }
        float GetHistoryWeight() const
        {
            return historyWeight;
        }
        float GetVarianceGamma() const
        {
            return varianceGamma;
        }
        float GetSharpen() const
        {
            return sharpen;
        }
        SceneTsaaDebug GetDebug() const
        {
            return debug;
        }
        bool GetStatistics() const
        {
            return statistics;
        }
        void SetStatistics(bool value)
        {
            statistics = value;
        }
        bool operator==(const SceneTsaaSettings &) const = default;
    };

    std::optional<RendererError> ValidateSceneTsaa(const SceneTsaaSettings &);
    Vector2                      SceneTsaaJitter(uint32_t phase);
    // Projection is Y-up; jitter is measured in top-left-origin pixels.
    Matrix4 SceneTsaaProjection(const Matrix4 &, Vector2 jitter, Extent2D);
} // namespace sky::aurora
