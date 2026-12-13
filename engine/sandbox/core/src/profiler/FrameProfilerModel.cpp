//
// Created on 2026/12/13.
//

#include <editor/core/profiler/FrameProfilerModel.h>

#include <algorithm>
#include <cmath>

namespace sky::editor {

    namespace {
        constexpr double kSmoothingAlpha = 0.15;

        double SanitizeNonNegative(double value) noexcept
        {
            return std::isfinite(value) && value > 0.0 ? value : 0.0;
        }

        double Smooth(double previous, double current, bool first) noexcept
        {
            return first ? current : previous + kSmoothingAlpha * (current - previous);
        }
    } // namespace

    void FrameProfilerModel::PushSample(const FrameProfilerSample &sample)
    {
        const bool first = sampleCount == 0;
        latest           = sample;
        ++sampleCount;

        const double frameMs = SanitizeNonNegative(sample.frameIntervalMs);
        if (frameMs > 0.0) {
            smoothedFrameMs = Smooth(smoothedFrameMs, frameMs, smoothedFrameMs <= 0.0);
            if (smoothedFrameMs > 0.0) {
                smoothedFps = static_cast<float>(std::clamp(1000.0 / smoothedFrameMs, 0.0, 9999.0));
            }
        }

        const double applyMs      = SanitizeNonNegative(sample.applyMs);
        const double prepareMs    = SanitizeNonNegative(sample.prepareMs);
        const double buildGraphMs = SanitizeNonNegative(sample.buildGraphMs);
        const double compileMs    = SanitizeNonNegative(sample.compileMs);
        const double encodeWaitMs = SanitizeNonNegative(sample.encodeWaitMs);
        const double submitMs     = SanitizeNonNegative(sample.submitMs);
        const double totalCpuMs   = SanitizeNonNegative(sample.totalCpuMs);

        smoothedApplyMs      = Smooth(smoothedApplyMs, applyMs, first);
        smoothedPrepareMs    = Smooth(smoothedPrepareMs, prepareMs, first);
        smoothedBuildGraphMs = Smooth(smoothedBuildGraphMs, buildGraphMs, first);
        smoothedCompileMs    = Smooth(smoothedCompileMs, compileMs, first);
        smoothedEncodeWaitMs = Smooth(smoothedEncodeWaitMs, encodeWaitMs, first);
        smoothedSubmitMs     = Smooth(smoothedSubmitMs, submitMs, first);
        smoothedCpuMs        = Smooth(smoothedCpuMs, totalCpuMs, first);

        if (sample.gpuProfileAvailable) {
            const double gpuMs = SanitizeNonNegative(sample.gpuTotalMs);
            smoothedGpuMs      = Smooth(smoothedGpuMs, gpuMs, !hasGpuSample);
            hasGpuSample       = true;
        } else {
            smoothedGpuMs = 0.0;
            hasGpuSample  = false;
        }
    }

    void FrameProfilerModel::Reset()
    {
        latest               = {};
        sampleCount          = 0;
        smoothedFps          = 0.0f;
        smoothedFrameMs      = 0.0;
        smoothedCpuMs        = 0.0;
        smoothedGpuMs        = 0.0;
        smoothedApplyMs      = 0.0;
        smoothedPrepareMs    = 0.0;
        smoothedBuildGraphMs = 0.0;
        smoothedCompileMs    = 0.0;
        smoothedEncodeWaitMs = 0.0;
        smoothedSubmitMs     = 0.0;
        hasGpuSample         = false;
    }

    void FrameProfilerModel::SetGpuProfilingToggle(std::function<bool()> getter, std::function<bool(bool)> setter)
    {
        gpuProfilingGetter = std::move(getter);
        gpuProfilingSetter = std::move(setter);
    }

    bool FrameProfilerModel::IsGpuProfilingEnabled() const
    {
        return gpuProfilingGetter ? gpuProfilingGetter() : latest.gpuProfileAvailable;
    }

    bool FrameProfilerModel::SetGpuProfilingEnabled(bool enabled)
    {
        return gpuProfilingSetter ? gpuProfilingSetter(enabled) : false;
    }

    bool FrameProfilerModel::ToggleGpuProfiling()
    {
        return SetGpuProfilingEnabled(!IsGpuProfilingEnabled());
    }

    void FrameProfilerModel::SetAliasingModeToggle(std::function<FrameAliasingMode()> getter, std::function<bool(FrameAliasingMode)> setter)
    {
        aliasingModeGetter = std::move(getter);
        aliasingModeSetter = std::move(setter);
    }

    FrameAliasingMode FrameProfilerModel::GetAliasingMode() const
    {
        return aliasingModeGetter ? aliasingModeGetter() : latest.aliasingMode;
    }

    bool FrameProfilerModel::SetAliasingMode(FrameAliasingMode mode)
    {
        if (!IsValidFrameAliasingMode(mode))
            return false;
        return aliasingModeSetter ? aliasingModeSetter(mode) : false;
    }

    bool FrameProfilerModel::ToggleAliasingMode()
    {
        const auto next = GetAliasingMode() == FrameAliasingMode::HEAP ? FrameAliasingMode::OBJECT : FrameAliasingMode::HEAP;
        return SetAliasingMode(next);
    }

    double FrameProfilerModel::AliasingSavingsPercent(uint64_t logicalBytes, uint64_t physicalBytes) noexcept
    {
        if (logicalBytes == 0 || physicalBytes >= logicalBytes)
            return 0.0;
        return 100.0 * static_cast<double>(logicalBytes - physicalBytes) / static_cast<double>(logicalBytes);
    }

    double FrameProfilerModel::CacheHitRatePercent(uint64_t hits, uint64_t misses) noexcept
    {
        const uint64_t total = hits + misses;
        if (total == 0)
            return 0.0;
        return 100.0 * static_cast<double>(hits) / static_cast<double>(total);
    }

} // namespace sky::editor
