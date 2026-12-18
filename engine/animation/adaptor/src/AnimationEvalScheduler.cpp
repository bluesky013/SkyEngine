#include "AnimationEvalScheduler.h"

#include <core/async/ThreadPool.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

namespace sky::animation {

    namespace {
        struct AnimationWorkerContext final : public ThreadContext {
            AnimationWorkerScratch scratch;

            void OnAttach(uint32_t) override
            {
                scratch.Reserve(ANIM_MAX_BONE);
            }
        };
    } // namespace

    AnimationEvalScheduler::AnimationEvalScheduler(uint32_t workerCount)
    {
        mainScratch.Reserve(ANIM_MAX_BONE);
        const uint32_t hw    = std::max(1u, std::thread::hardware_concurrency());
        const uint32_t count = workerCount > 0 ? workerCount : std::clamp(hw > 1 ? hw - 1 : 1u, 1u, 8u);
        if (count > 1) {
            pool = std::make_unique<ThreadPool>(count, [](uint32_t) -> ThreadContext * { return new AnimationWorkerContext(); });
        }
    }

    AnimationEvalScheduler::~AnimationEvalScheduler()
    {
        Drain();
        pool.reset();
    }

    void AnimationEvalScheduler::Drain()
    {
        if (pool) {
            pool->WaitIdle();
        }
    }

    EvalBatchStats AnimationEvalScheduler::Execute(uint32_t itemCount, const std::function<void(uint32_t, AnimationWorkerScratch &)> &fn)
    {
        return Execute(itemCount, EvalDispatchOptions{forceSerial, serialThreshold, itemsPerChunk}, fn);
    }

    EvalBatchStats AnimationEvalScheduler::Execute(uint32_t                                                       itemCount,
                                                   const EvalDispatchOptions                                     &options,
                                                   const std::function<void(uint32_t, AnimationWorkerScratch &)> &fn)
    {
        EvalBatchStats stats;
        stats.evaluatedCount = itemCount;
        if (itemCount == 0 || !fn) {
            return stats;
        }

        const auto     t0         = std::chrono::steady_clock::now();
        const bool     runSerial  = forceSerial || options.forceSerial || !pool || itemCount <= options.serialThreshold;
        if (runSerial) {
            stats.serialFallback = true;
            stats.parallelChunks = 1;
            for (uint32_t i = 0; i < itemCount; ++i) {
                fn(i, mainScratch);
            }
            const auto t1   = std::chrono::steady_clock::now();
            stats.evalCpuMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            return stats;
        }

        const uint32_t chunkSize  = std::max(1u, options.itemsPerChunk);
        const uint32_t chunkCount = 1u + (itemCount - 1u) / chunkSize;
        const uint32_t maxTasks   = pool->GetThreadCount() * ThreadPool::GetLocalQueueCapacity();

        if (chunkCount <= 1 || chunkCount > maxTasks) {
            stats.serialFallback = true;
            stats.parallelChunks = 1;
            for (uint32_t i = 0; i < itemCount; ++i) {
                fn(i, mainScratch);
            }
            const auto t1   = std::chrono::steady_clock::now();
            stats.evalCpuMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            return stats;
        }

        stats.serialFallback = false;
        stats.parallelChunks = chunkCount;

        struct alignas(64) ChunkRange {
            uint32_t begin = 0;
            uint32_t end   = 0;
        };
        std::vector<ChunkRange> chunks(chunkCount);
        std::vector<ThreadTask> tasks;
        tasks.reserve(chunkCount);

        for (uint32_t c = 0; c < chunkCount; ++c) {
            chunks[c].begin = c * chunkSize;
            chunks[c].end   = std::min(itemCount, chunks[c].begin + chunkSize);
            const ChunkRange *rangePtr = &chunks[c];
            const auto       *fnPtr    = &fn;
            tasks.emplace_back([rangePtr, fnPtr](ThreadContext &ctx) {
                auto &workerCtx = static_cast<AnimationWorkerContext &>(ctx);
                for (uint32_t i = rangePtr->begin; i < rangePtr->end; ++i) {
                    (*fnPtr)(i, workerCtx.scratch);
                }
            });
        }

        pool->ScheduleBatch(tasks);
        pool->WaitIdle();

        const auto t1   = std::chrono::steady_clock::now();
        stats.evalCpuMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        return stats;
    }

} // namespace sky::animation
