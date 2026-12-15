#include <aurora/adaptor/renderer/AssetExecutorStreamingScheduler.h>

#include <framework/asset/AssetExecutor.h>

#include <utility>

namespace sky::aurora {
    bool AssetExecutorStreamingScheduler::Submit(uint32_t priority, std::function<void()> task)
    {
        AssetExecutor::Get()->SubmitStreaming(priority, std::move(task));
        return true;
    }

    void AssetExecutorStreamingScheduler::WaitAll()
    {
        AssetExecutor::Get()->WaitForStreaming();
    }
} // namespace sky::aurora
