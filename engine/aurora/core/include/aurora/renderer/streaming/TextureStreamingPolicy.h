#pragma once

#include <aurora/renderer/streaming/TextureStreamingTypes.h>

#include <cstdint>
#include <map>
#include <tuple>

namespace sky::aurora {

    class TextureStreamingPolicy {
    public:
        explicit TextureStreamingPolicy(TextureStreamingConfig config = {});

        TextureStreamingPlan
        Update(const TextureStreamingFrame &frame, std::span<const TextureStreamingCandidate> textures, const DeviceMemoryInfo &memoryInfo);

        const TextureStreamingStats &GetStats() const
        {
            return stats_;
        }
        const TextureStreamingConfig &GetConfig() const
        {
            return config_;
        }
        void SetConfig(const TextureStreamingConfig &config)
        {
            config_ = config;
        }
        void SetBudgetPool(BudgetPoolId poolId) noexcept
        {
            budgetPool_ = poolId;
        }
        BudgetPoolId GetBudgetPool() const noexcept
        {
            return budgetPool_;
        }

    private:
        using Id = std::tuple<Uuid, uint64_t, uint64_t, uint64_t>;

        struct State {
            ResidencyLevel level                = ResidencyLevel::UNLOADED;
            ResidencyLevel lastObservedResident = ResidencyLevel::UNLOADED;
            uint32_t       mip                  = 0;
            uint32_t       framesAtLower        = 0;
            uint32_t       framesUnloaded       = 0;
            uint64_t       residentSinceFrame   = 0;
            bool           initialized          = false;
            bool           downgradeArmed       = false;
        };

        TextureStreamingConfig config_;
        TextureStreamingStats  stats_;
        BudgetPoolId           budgetPool_ = INVALID_BUDGET_POOL;
        std::map<Id, State>    states_;
    };

    class TextureStreamingManager {
    public:
        TextureStreamingManager(TextureStreamingConfig config, std::unique_ptr<ITextureResidencyBackend> backend);

        TextureStreamingStats
        Update(const TextureStreamingFrame &frame, std::span<const TextureStreamingCandidate> textures, const DeviceMemoryInfo &memoryInfo);

        void SetSources(std::span<const StreamingTextureSource> sources);
        void ClearSources();
        void Drain(std::vector<RenderResourcePayload> &payloads, std::vector<RenderResourceKey> &releases, std::vector<std::string> &errors);
        void ConfirmAdopted(const RenderResourceKey &key);
        void ConfirmRetired(const RenderResourceKey &key);
        void NotifyUploadFailed(const RenderResourceKey &key);
        void SetBudgetPool(BudgetPoolId poolId);
        bool HasSource(const RenderResourceKey &key) const;

        TextureStreamingPolicy &GetPolicy()
        {
            return policy_;
        }
        const TextureStreamingConfig &GetConfig() const
        {
            return policy_.GetConfig();
        }
        ITextureResidencyBackend *GetBackend() const
        {
            return backend_.get();
        }

    private:
        TextureStreamingPolicy                    policy_;
        std::unique_ptr<ITextureResidencyBackend> backend_;
    };

} // namespace sky::aurora
