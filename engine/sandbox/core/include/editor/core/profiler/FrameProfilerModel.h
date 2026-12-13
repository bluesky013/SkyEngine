//
// Created on 2026/12/13.
//

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sky::editor {

    enum class FrameAliasingMode : uint8_t {
        OBJECT = 0,
        HEAP   = 1,
        END
    };

    inline bool IsValidFrameAliasingMode(FrameAliasingMode mode) noexcept
    {
        return static_cast<uint8_t>(mode) < static_cast<uint8_t>(FrameAliasingMode::END);
    }

    struct FrameProfilerPassSample {
        std::string label;
        double      gpuMs = 0.0;
    };

    struct FrameProfilerSample {
        uint64_t                             sequence              = 0;
        double                               frameIntervalMs       = 0.0;
        double                               gpuTotalMs            = 0.0;
        bool                                 gpuProfileAvailable   = false;
        std::vector<FrameProfilerPassSample> gpuPasses;

        uint32_t totalPasses       = 0;
        uint32_t livePasses        = 0;
        uint32_t culledPasses      = 0;
        uint32_t rasterPasses      = 0;
        uint32_t computePasses     = 0;
        uint32_t copyPasses        = 0;
        uint32_t customPasses      = 0;
        uint32_t drawCalls         = 0;
        uint32_t computeDispatches = 0;
        uint32_t barriers          = 0;

        uint32_t prepareWorkers        = 1;
        uint32_t encodeWorkers         = 1;
        uint32_t prepareChunks         = 0;
        bool     prepareSerialFallback = false;
        uint32_t encodeTasks           = 0;
        uint32_t encodeBatches         = 0;
        bool     encodeSerialFallback  = false;

        double applyMs      = 0.0;
        double prepareMs    = 0.0;
        double buildGraphMs = 0.0;
        double compileMs    = 0.0;
        double encodeWaitMs = 0.0;
        double submitMs     = 0.0;
        double totalCpuMs   = 0.0;

        FrameAliasingMode aliasingMode           = FrameAliasingMode::OBJECT;
        uint64_t          transientLogicalBytes  = 0;
        uint64_t          transientPhysicalBytes = 0;
        uint32_t          transientHeapBlocks    = 0;
        uint32_t          transientObjectAliases = 0;
        uint32_t          transientHeapAliases   = 0;
        uint64_t          transientEvictions     = 0;

        uint32_t uploadPages      = 0;
        uint32_t uploadCopyPasses = 0;
        uint64_t uploadBytes      = 0;

        uint64_t psoHits            = 0;
        uint64_t psoMisses          = 0;
        uint64_t renderPassHits     = 0;
        uint64_t renderPassMisses   = 0;
        uint64_t framebufferHits    = 0;
        uint64_t framebufferMisses  = 0;
        uint32_t framebufferEntries = 0;

        uint32_t resourceDescriptorsUsed = 0;
        uint32_t samplerDescriptorsUsed  = 0;
        uint32_t descriptorSetsUsed      = 0;
    };

    class FrameProfilerModel {
    public:
        void PushSample(const FrameProfilerSample &sample);
        void Reset();

        bool HasSamples() const noexcept
        {
            return sampleCount > 0;
        }
        uint64_t SampleCount() const noexcept
        {
            return sampleCount;
        }
        float SmoothedFps() const noexcept
        {
            return smoothedFps;
        }
        double SmoothedFrameMs() const noexcept
        {
            return smoothedFrameMs;
        }
        double SmoothedCpuMs() const noexcept
        {
            return smoothedCpuMs;
        }
        double SmoothedGpuMs() const noexcept
        {
            return smoothedGpuMs;
        }
        double SmoothedApplyMs() const noexcept
        {
            return smoothedApplyMs;
        }
        double SmoothedPrepareMs() const noexcept
        {
            return smoothedPrepareMs;
        }
        double SmoothedBuildGraphMs() const noexcept
        {
            return smoothedBuildGraphMs;
        }
        double SmoothedCompileMs() const noexcept
        {
            return smoothedCompileMs;
        }
        double SmoothedEncodeWaitMs() const noexcept
        {
            return smoothedEncodeWaitMs;
        }
        double SmoothedSubmitMs() const noexcept
        {
            return smoothedSubmitMs;
        }
        const FrameProfilerSample &Latest() const noexcept
        {
            return latest;
        }

        void SetGpuProfilingToggle(std::function<bool()> getter, std::function<bool(bool)> setter);
        bool IsGpuProfilingEnabled() const;
        bool SetGpuProfilingEnabled(bool enabled);
        bool ToggleGpuProfiling();

        void SetAliasingModeToggle(std::function<FrameAliasingMode()> getter, std::function<bool(FrameAliasingMode)> setter);
        FrameAliasingMode GetAliasingMode() const;
        bool              SetAliasingMode(FrameAliasingMode mode);
        bool              ToggleAliasingMode();

        static double AliasingSavingsPercent(uint64_t logicalBytes, uint64_t physicalBytes) noexcept;
        static double CacheHitRatePercent(uint64_t hits, uint64_t misses) noexcept;

    private:
        FrameProfilerSample latest;
        uint64_t            sampleCount          = 0;
        float               smoothedFps          = 0.0f;
        double              smoothedFrameMs      = 0.0;
        double              smoothedCpuMs        = 0.0;
        double              smoothedGpuMs        = 0.0;
        double              smoothedApplyMs      = 0.0;
        double              smoothedPrepareMs    = 0.0;
        double              smoothedBuildGraphMs = 0.0;
        double              smoothedCompileMs    = 0.0;
        double              smoothedEncodeWaitMs = 0.0;
        double              smoothedSubmitMs     = 0.0;
        bool                hasGpuSample         = false;

        std::function<bool()>                  gpuProfilingGetter;
        std::function<bool(bool)>              gpuProfilingSetter;
        std::function<FrameAliasingMode()>     aliasingModeGetter;
        std::function<bool(FrameAliasingMode)> aliasingModeSetter;
    };

} // namespace sky::editor
