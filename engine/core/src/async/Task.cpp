//
// Created by blues on 2024/9/6.
//

#include <core/async/Task.h>

#include <algorithm>
#include <thread>

namespace sky {
    void Task::StartAsync()
    {
        if (IsWorking()) {
            return;
        }

        PrepareWork();

        CounterPtr<Task> thisTask = this;
        auto             state    = std::make_shared<WaitState>();
        waitState                 = state;

        handle = TaskExecutor::Get()->GetPool().CreateTask([thisTask, state](ThreadContext &) mutable {
            const bool result = thisTask->DoWork();
            thisTask->OnComplete(result);
            // Release worker's Task ownership before signaling Wait() so caller-side teardown never races with worker destruction.
            thisTask = nullptr;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->done.store(true, std::memory_order_release);
            }
            state->cv.notify_all();
        });

        for (const auto &dep : dependencies) {
            handle->DependsOn(dep);
        }
        dependencies.clear();

        TaskExecutor::Get()->GetPool().Submit(handle);
    }

    void Task::Wait() const
    {
        auto state = waitState;
        if (handle == nullptr || !state || state->done.load(std::memory_order_acquire)) {
            return;
        }
        std::unique_lock<std::mutex> lock(state->mutex);
        state->cv.wait(lock, [&state]() { return state->done.load(std::memory_order_acquire); });
    }

    bool Task::IsWorking() const
    {
        const auto state = waitState;
        return handle != nullptr && state && !state->done.load(std::memory_order_acquire);
    }

    void Task::ResetTask()
    {
        handle = nullptr;
        waitState.reset();
        dependencies.clear();
    }

    TaskExecutor::TaskExecutor(size_t N)
    {
        const uint32_t count = N != 0 ? static_cast<uint32_t>(N) : std::max<uint32_t>(1, std::thread::hardware_concurrency());
        pool                 = std::make_unique<ThreadPool>(count);
    }

    void TaskExecutor::WaitForAll()
    {
        pool->WaitIdle();
    }
} // namespace sky
