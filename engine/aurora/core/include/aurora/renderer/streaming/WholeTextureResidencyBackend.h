#pragma once

#include <aurora/renderer/streaming/StreamingReadScheduler.h>
#include <aurora/renderer/streaming/TextureStreamingPolicy.h>
#include <core/budget/BudgetTypes.h>

#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace sky::aurora {

    class WholeTextureResidencyBackend final : public ITextureResidencyBackend {
    public:
        // The scheduler is host-owned and must outlive this backend; null runs reads inline.
        explicit WholeTextureResidencyBackend(TextureStreamingConfig config = {}, IStreamingReadScheduler *scheduler = nullptr);
        ~WholeTextureResidencyBackend() override;

        ResidencyGranularity GetGranularity() const override
        {
            return ResidencyGranularity::WHOLE_TEXTURE;
        }

        bool                  Request(const ResidencyRequest &request) override;
        void                  Release(const RenderResourceKey &key) override;
        void                  Tick(uint64_t frameIndex) override;
        TextureStreamingStats GetStats() const override;

        void   SetSources(std::span<const StreamingTextureSource> sources) override;
        void   ClearSources() override;
        size_t SourceCount() const;
        void   Drain(std::vector<RenderResourcePayload> &payloads, std::vector<RenderResourceKey> &releases, std::vector<std::string> &errors) override;
        void ConfirmAdopted(const RenderResourceKey &key) override;
        void ConfirmRetired(const RenderResourceKey &key) override;
        void NotifyUploadFailed(const RenderResourceKey &key) override;
        void SetBudgetPool(BudgetPoolId poolId) override;
        void SetRequireAdoptConfirmation(bool requireConfirm) override;
        bool HasSource(const RenderResourceKey &key) const override;
        void GetRegisteredSources(std::vector<StreamingTextureSource> &out) const override;

        bool QueryResidency(const RenderResourceKey &key, ResidencyLevel &level, uint64_t &bytes, uint32_t &mip) const override;
        void QueryLevels(
            const RenderResourceKey &key, bool &fallbackResident, bool &fullResident, uint64_t &fallbackBytes, uint64_t &fullBytes) const override;
        bool           IsPending(const RenderResourceKey &key) const;
        ResidencyLevel PendingLevel(const RenderResourceKey &key) const override;
        uint64_t       PendingBytes(const RenderResourceKey &key) const override;
        uint64_t       TotalPendingBytes() const override;
        uint64_t       TotalRetiringBytes() const override;

    private:
        using Id = std::tuple<Uuid, uint64_t, uint64_t, uint64_t>;

        struct PendingRead {
            BudgetReservation reservation;
            uint64_t          expectedBytes = 0;
        };
        struct Completed {
            RenderResourcePayload payload;
            RenderResourceKey     key;
            std::string           error;
            uint32_t              residentMip   = 0;
            BudgetReservation     reservation;
            uint64_t              expectedBytes = 0;
        };
        struct Uploading {
            ResidencyLevel    level = ResidencyLevel::UNLOADED;
            uint64_t          bytes = 0;
            uint32_t          mip   = 0;
            BudgetReservation reservation;
        };
        struct Resident {
            ResidencyLevel level = ResidencyLevel::UNLOADED;
            uint64_t       bytes = 0;
            uint32_t       mip   = 0;
        };

        static Id MakeId(const RenderResourceKey &key);

        mutable std::mutex                               mutex_;
        std::condition_variable                          inflight_;
        std::map<Id, StreamingTextureSource>                 sources_;
        std::map<Id, std::map<ResidencyLevel, Resident>>     resident_;
        std::map<std::pair<Id, ResidencyLevel>, Resident>    retiring_;
        std::map<std::pair<Id, ResidencyLevel>, PendingRead> pending_;
        std::map<std::pair<Id, ResidencyLevel>, Uploading>   uploading_;
        std::vector<Completed>                           completed_;
        std::vector<RenderResourceKey>                   releases_;
        TextureStreamingConfig                           config_;
        IStreamingReadScheduler                         *scheduler_              = nullptr;
        BudgetPoolId                                     budgetPool_             = INVALID_BUDGET_POOL;
        bool                                             requireAdoptConfirm_    = false;
        uint32_t                                         outstanding_            = 0;
    };

} // namespace sky::aurora
