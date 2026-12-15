#pragma once

#include <aurora/renderer/streaming/StreamingReadScheduler.h>
#include <core/environment/Singleton.h>

namespace sky::aurora {

    // Host-side scheduler bridging Aurora core to AssetExecutor's prioritized streaming lane.
    class AssetExecutorStreamingScheduler final : public IStreamingReadScheduler, public Singleton<AssetExecutorStreamingScheduler> {
    public:
        bool Submit(uint32_t priority, std::function<void()> task) override;
        void WaitAll() override;

    private:
        friend class Singleton<AssetExecutorStreamingScheduler>;
        AssetExecutorStreamingScheduler() = default;
    };

} // namespace sky::aurora
