#pragma once

#include <animation/graph/CompiledProgram.h>

#include <cstdint>
#include <functional>
#include <memory>

namespace sky {
    class ThreadPool;
}

namespace sky::animation {

    struct EvalBatchStats {
        uint32_t evaluatedCount = 0;
        uint32_t parallelChunks = 0;
        bool     serialFallback = true;
        double   evalCpuMs      = 0.0;
    };

    struct EvalDispatchOptions {
        bool     forceSerial     = false;
        uint32_t serialThreshold = 4u;
        uint32_t itemsPerChunk   = 4u;
    };

    // World-agnostic parallel batch evaluation scheduler backed by Core::ThreadPool.
    // Every worker thread owns a reusable AnimationWorkerScratch via ThreadContext (zero allocation, zero locks).
    class AnimationEvalScheduler {
    public:
        explicit AnimationEvalScheduler(uint32_t workerCount = 0);
        ~AnimationEvalScheduler();

        AnimationEvalScheduler(const AnimationEvalScheduler &)            = delete;
        AnimationEvalScheduler &operator=(const AnimationEvalScheduler &) = delete;

        void SetForceSerial(bool force) noexcept { forceSerial = force; }
        bool GetForceSerial() const noexcept { return forceSerial; }
        void SetSerialThreshold(uint32_t threshold) noexcept { serialThreshold = threshold; }
        void SetItemsPerChunk(uint32_t count) noexcept { itemsPerChunk = count > 0 ? count : 1u; }

        // Execute `itemCount` independent animation evaluation items in parallel chunks (or serial below threshold).
        // `fn(index, scratch)` MUST only read immutable shared assets and write exclusively to item `index`'s workspace.
        EvalBatchStats Execute(uint32_t itemCount, const std::function<void(uint32_t, AnimationWorkerScratch &)> &fn);
        EvalBatchStats Execute(uint32_t                                                         itemCount,
                               const EvalDispatchOptions                                       &options,
                               const std::function<void(uint32_t, AnimationWorkerScratch &)>   &fn);

        void Drain();

    private:
        std::unique_ptr<ThreadPool> pool;
        AnimationWorkerScratch      mainScratch;
        uint32_t                    serialThreshold = 4u;
        uint32_t                    itemsPerChunk   = 4u;
        bool                        forceSerial     = false;
    };

} // namespace sky::animation
