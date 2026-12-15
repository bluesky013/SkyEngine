#include <aurora/adaptor/renderer/AssetExecutorStreamingScheduler.h>

#include <aurora/renderer/RendererTypes.h>
#include <framework/asset/AssetExecutor.h>
#include <framework/budget/BudgetCoordinator.h>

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

    void ConfigureAuroraStreamingHost(RendererInitInfo &info)
    {
        info.streamingScheduler  = AssetExecutorStreamingScheduler::Get();
        info.onMemoryInfoUpdated = [](const DeviceMemoryInfo &memory) {
            if (auto *coord = BudgetCoordinator::Get(); coord != nullptr && coord->IsInitialized()) {
                coord->UpdateHardwareMemory({
                    .valid           = memory.valid,
                    .budgetBytes     = memory.budgetBytes,
                    .usageBytes      = memory.usageBytes,
                    .availableBytes  = memory.availableBytes,
                    .isUnifiedMemory = memory.isUnifiedMemory,
                });
            }
        };
    }
} // namespace sky::aurora
