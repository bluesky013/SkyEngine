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
    } // namespace

    AssetExecutor::AssetExecutor() : ioPool(IoWorkerCount()), loaderPool(LoaderWorkerCount())
    {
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
