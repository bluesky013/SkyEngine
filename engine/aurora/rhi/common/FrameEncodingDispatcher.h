#pragma once

#include <aurora/rdg/FrameExecutionTypes.h>
#include <common/FrameContext.h>
#include <core/async/ThreadPool.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace sky::aurora {
    constexpr uint32_t kMinDrawsPerParallelChunk = 32;

    inline uint32_t AdaptiveDrawChunkSize(uint32_t drawCount, uint32_t workerCount, uint32_t maxChunks) noexcept
    {
        if (maxChunks <= 1 || workerCount <= 1 || drawCount <= kMinDrawsPerParallelChunk)
            return drawCount;
        const uint32_t targetChunks = std::min<uint32_t>(maxChunks, std::max<uint32_t>(2u, workerCount * 2));
        return std::max<uint32_t>(kMinDrawsPerParallelChunk, (drawCount + targetChunks - 1) / targetChunks);
    }

    struct FrameEncodeWorker final : ThreadContext {
        explicit FrameEncodeWorker(uint32_t index) : index(index)
        {
        }
        uint32_t index;
    };

    template <class PoolT, class CmdT>
    struct WorkerPartition {
        std::unique_ptr<PoolT> pool;
        std::vector<CmdT>      commands;
        // Tracks EncodingTicket::sessionId so same-lease retries reset worker pools cleanly.
        uint64_t sessionId = 0;
        uint32_t issued    = 0;
    };

    template <class PlanT, class FragmentT, class ProfileT>
    struct FrameEncodingBatch {
        EncodingTicket                         ticket;
        std::shared_ptr<PlanT>                 plan;
        std::shared_ptr<ProfileT>              profile;
        std::vector<FragmentT>                 fragments;
        std::vector<std::optional<FrameError>> errors;
        std::function<void()>                  onComplete;
        std::atomic_uint32_t                   nextItem{0};
        std::atomic_uint32_t                   remainingWorkers{0};
        std::atomic_bool                       done{true};
        std::atomic_bool                       cancelled{false};
        uint32_t                               itemCount = 0;
    };

    template <class BatchT, class EncodeFn>
    std::optional<FrameError> DispatchParallelBatch(ThreadPool              &pool,
                                                    uint32_t                 maxRecordings,
                                                    std::unique_ptr<BatchT> &batch,
                                                    size_t                   count,
                                                    std::function<void()>    onComplete,
                                                    const char              *budgetError,
                                                    const char              *rejectError,
                                                    EncodeFn               &&encodeTask)
    {
        if (count > maxRecordings)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, budgetError};
        if (pool.GetThreadCount() == 0)
            return FrameError{FrameErrorCode::ENCODE_FAILED, rejectError};
        batch->fragments.resize(count);
        batch->errors.resize(count);
        batch->onComplete = std::move(onComplete);
        batch->itemCount  = static_cast<uint32_t>(count);
        batch->nextItem.store(0, std::memory_order_relaxed);
        if (count == 0) {
            batch->done.store(true, std::memory_order_release);
            return {};
        }
        const uint32_t workerJobs = std::min<uint32_t>(batch->itemCount, pool.GetThreadCount());
        batch->remainingWorkers.store(workerJobs, std::memory_order_relaxed);
        batch->done.store(false, std::memory_order_release);

        SmallVector<ThreadTask, 16> jobs;
        auto                        fn = std::forward<EncodeFn>(encodeTask);
        for (uint32_t w = 0; w < workerJobs; ++w) {
            jobs.push_back(ThreadTask([ptr = batch.get(), fn](ThreadContext &thread) {
                const uint32_t workerIndex = static_cast<FrameEncodeWorker &>(thread).index;
                for (;;) {
                    if (ptr->cancelled.load(std::memory_order_acquire))
                        break;
                    const uint32_t item = ptr->nextItem.fetch_add(1, std::memory_order_relaxed);
                    if (item >= ptr->itemCount)
                        break;
                    if (!fn(*ptr, item, workerIndex) && !ptr->errors[item])
                        ptr->errors[item] = FrameError{FrameErrorCode::ENCODE_FAILED};
                }
                if (ptr->remainingWorkers.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                    // Copy notify before publishing done so the coordinator may destroy the batch immediately.
                    auto notify = ptr->onComplete;
                    ptr->done.store(true, std::memory_order_release);
                    if (notify)
                        notify();
                }
            }));
        }
        pool.ScheduleBatch({jobs.begin(), jobs.size()});
        return {};
    }

    template <class BatchT, class FinishFn, class PublishFn, class CancelFn>
    bool PollParallelBatch(std::unique_ptr<BatchT> &session,
                           const EncodingTicket    &ticket,
                           FinishFn               &&finish,
                           PublishFn              &&publish,
                           CancelFn               &&publishCancelled)
    {
        if (!session || session->ticket != ticket)
            return false;
        if (!session->done.load(std::memory_order_acquire))
            return true;
        auto completedSession = std::move(session);
        if (auto *error = FindEncodingFailure(completedSession->errors))
            publish(ticket, std::move(*error));
        else if (completedSession->cancelled.load(std::memory_order_acquire))
            publishCancelled(ticket);
        else
            publish(ticket, finish(*completedSession));
        return false;
    }
} // namespace sky::aurora
