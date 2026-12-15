//
// Created by blues on 2024/6/29.
//

#include <framework/asset/AssetExecutor.h>

#include <algorithm>
#include <thread>

namespace sky {

    namespace {
        uint32_t IoWorkerCount()
        {
            const uint32_t hw = std::max(1U, std::thread::hardware_concurrency());
            return std::clamp(hw / 2U, 2U, 4U);
        }

        uint32_t LoaderWorkerCount()
        {
            const uint32_t hw = std::max(1U, std::thread::hardware_concurrency());
            return std::max(2U, hw / 2U);
        }

        uint32_t CookWorkerCount()
        {
            const uint32_t hw = std::max(1U, std::thread::hardware_concurrency());
            return std::max(1U, hw > 1U ? hw - 1U : 1U);
        }

        uint32_t StreamingThreadCount()
        {
            return std::clamp(std::thread::hardware_concurrency() / 4U, 1U, 4U);
        }
    } // namespace

    AssetExecutor::StreamingLane::StreamingLane(uint32_t threadCount)
    {
        threads.reserve(threadCount);
        for (uint32_t i = 0; i < threadCount; ++i) {
            threads.emplace_back([this] { Loop(); });
        }
    }

    AssetExecutor::StreamingLane::~StreamingLane()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        wake.notify_all();
        for (auto &thread : threads) {
            if (thread.joinable()) {
                thread.join();
            }
        }
    }

    bool AssetExecutor::StreamingLane::Compare::operator()(const Job &a, const Job &b) const
    {
        if (a.priority != b.priority) {
            return a.priority < b.priority; // max-heap: highest priority served first
        }
        return a.sequence > b.sequence; // FIFO within the same priority
    }

    void AssetExecutor::StreamingLane::Submit(uint32_t priority, std::function<void()> task)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            queue.push(Job{priority, sequence++, std::move(task)});
        }
        wake.notify_one();
    }

    void AssetExecutor::StreamingLane::WaitIdle()
    {
        std::unique_lock<std::mutex> lock(mutex);
        idle.wait(lock, [this] { return queue.empty() && active == 0; });
    }

    void AssetExecutor::StreamingLane::Loop()
    {
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            wake.wait(lock, [this] { return stopping || !queue.empty(); });
            if (queue.empty()) {
                if (stopping) {
                    return;
                }
                continue;
            }
            Job job = std::move(const_cast<Job &>(queue.top()));
            queue.pop();
            ++active;
            lock.unlock();
            job.task();
            lock.lock();
            --active;
            if (queue.empty() && active == 0) {
                idle.notify_all();
            }
        }
    }

    AssetExecutor::AssetExecutor()
        : ioPool(IoWorkerCount())
        , loaderPool(LoaderWorkerCount())
        , streamingLane(StreamingThreadCount())
    {
    }

    void AssetExecutor::SubmitStreaming(uint32_t priority, std::function<void()> task)
    {
        streamingLane.Submit(priority, std::move(task));
    }

    void AssetExecutor::WaitForStreaming()
    {
        streamingLane.WaitIdle();
    }

    AssetExecutor::~AssetExecutor()
    {
        WaitForAll();
        // Destroy cookPool first while ioPool/loaderPool and sync primitives remain alive.
        {
            std::lock_guard<std::mutex> lock(cookPoolMutex);
            cookPool.reset();
        }
        ioPool.WaitIdle();
        loaderPool.WaitIdle();
    }

    ThreadPool &AssetExecutor::EnsureCookPool()
    {
        std::lock_guard<std::mutex> lock(cookPoolMutex);
        if (!cookPool) {
            cookPool = std::make_unique<ThreadPool>(CookWorkerCount());
        }
        return *cookPool;
    }

    void AssetExecutor::WaitForLoads()
    {
        for (;;) {
            ioPool.WaitIdle();
            loaderPool.WaitIdle();
            if (activeLoadTasks.load(std::memory_order_acquire) == 0) {
                break;
            }
            std::this_thread::yield();
        }
    }

    void AssetExecutor::WaitForAll()
    {
        for (;;) {
            ThreadPool *cook = nullptr;
            {
                std::lock_guard<std::mutex> lock(cookPoolMutex);
                cook = cookPool.get();
            }
            if (cook != nullptr) {
                cook->WaitIdle();
            }
            ioPool.WaitIdle();
            loaderPool.WaitIdle();
            streamingLane.WaitIdle();
            if (cook != nullptr) {
                cook->WaitIdle();
            }
            if (activeLoadTasks.load(std::memory_order_acquire) == 0 && activeCookTasks.load(std::memory_order_acquire) == 0) {
                std::lock_guard<std::mutex> lock(mutex);
                if (inflightKeys.empty()) {
                    break;
                }
            }
            std::this_thread::yield();
        }
    }

} // namespace sky
