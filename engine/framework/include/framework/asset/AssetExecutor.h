//
// Created by blues on 2024/6/29.
//

#pragma once

#include <atomic>
#include <core/async/ThreadPool.h>
#include <core/environment/Singleton.h>
#include <framework/asset/Asset.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sky {

    // Three-pool asset executor: ioPool (reads), loaderPool (deserialization), lazy cookPool (offline/editor cook).
    class AssetExecutor : public Singleton<AssetExecutor> {
    public:
        AssetExecutor();
        ~AssetExecutor() override;

        // Dispatch a read/header/bulk I/O task onto the dedicated ioPool.
        template <typename Func>
        std::pair<TaskNodePtr, std::future<void>> SubmitIoTask(Func &&func)
        {
            auto holder = std::make_shared<std::decay_t<Func>>(std::forward<Func>(func));
            activeLoadTasks.fetch_add(1, std::memory_order_acq_rel);
            auto node = ioPool.CreateTask([this, holder](ThreadContext &) mutable {
                (*holder)();
                activeLoadTasks.fetch_sub(1, std::memory_order_acq_rel);
            });
            auto future = node->GetFuture();
            ioPool.Submit(node);
            return {node, std::move(future)};
        }

        // Schedule func on loaderPool to run after all deps complete.
        template <typename Func>
        std::pair<TaskNodePtr, std::future<void>> DependentAsync(Func &&func, const std::vector<TaskNodePtr> &deps)
        {
            auto holder = std::make_shared<std::decay_t<Func>>(std::forward<Func>(func));
            activeLoadTasks.fetch_add(1, std::memory_order_acq_rel);
            auto node = loaderPool.CreateTask([this, holder](ThreadContext &) mutable {
                (*holder)();
                activeLoadTasks.fetch_sub(1, std::memory_order_acq_rel);
            });
            for (const auto &dep : deps) {
                if (dep) {
                    node->DependsOn(dep);
                }
            }
            // Obtain the future before submitting so completion cannot race the promise creation.
            auto future = node->GetFuture();
            loaderPool.Submit(node);
            return {node, std::move(future)};
        }

        template <typename Func>
        std::pair<TaskNodePtr, std::future<void>> DependentAsync(Func &&func)
        {
            return DependentAsync(std::forward<Func>(func), std::vector<TaskNodePtr>{});
        }

        // Schedule func on targetPool, deduped on key and tracked by WaitForAll.
        template <typename Func>
        void PushTask(const std::string &key, ThreadPool &targetPool, Func &&func, bool isCook = false)
        {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!inflightKeys.insert(key).second) {
                    return;
                }
            }
            struct TaskState {
                std::decay_t<Func> fn;
                std::string        key;
                bool               isCook;
            };
            auto  state   = std::make_shared<TaskState>(TaskState{std::forward<Func>(func), key, isCook});
            auto &counter = isCook ? activeCookTasks : activeLoadTasks;
            counter.fetch_add(1, std::memory_order_acq_rel);
            targetPool.Dispatch([this, state](ThreadContext &) mutable {
                state->fn();
                {
                    std::lock_guard<std::mutex> innerLock(mutex);
                    inflightKeys.erase(state->key);
                }
                (state->isCook ? activeCookTasks : activeLoadTasks).fetch_sub(1, std::memory_order_acq_rel);
            });
        }

        // Non-cook save work -> loaderPool.
        template <typename Func>
        void PushSavingTask(const std::string &key, Func &&func)
        {
            PushTask(key, loaderPool, std::forward<Func>(func), false);
        }

        // Cook build -> dedicated lazily-started cookPool, so ioPool/loaderPool are never occupied by a cook.
        template <typename Func>
        void PushCookTask(const std::string &key, Func &&func)
        {
            PushTask(key, EnsureCookPool(), std::forward<Func>(func), true);
        }

        // Cook workers may drain I/O and loader work; ioPool/loaderPool workers must never wait on their own pool.
        void WaitForLoads();
        void WaitForAll();

        AsyncTask CreateLoadBarrier()
        {
            auto node = loaderPool.CreateTask([](ThreadContext &) {});
            return {node, node->GetFuture().share()};
        }
        void CompleteLoadBarrier(const TaskNodePtr &node)
        {
            if (node) {
                loaderPool.Submit(node);
            }
        }

    private:
        ThreadPool &EnsureCookPool();

        // Sync primitives are declared BEFORE thread pools so pools always join before mutex/state destruction.
        mutable std::mutex              mutex;
        std::unordered_set<std::string> inflightKeys;
        std::atomic<uint32_t>           activeLoadTasks{0};
        std::atomic<uint32_t>           activeCookTasks{0};
        std::mutex                      cookPoolMutex;

        ThreadPool                  ioPool;
        ThreadPool                  loaderPool;
        std::unique_ptr<ThreadPool> cookPool;
    };

} // namespace sky
